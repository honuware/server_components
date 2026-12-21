#include "authorize_net_client.h"

#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <set>
#include <thread>

#include "authorize_net_json.h"
#include "util/json_value.h"
#include "util/payments/decimal_amount.h"

namespace AuthorizeNet {

namespace {

constexpr std::string_view kSandboxUrl = "https://apitest.authorize.net/xml/v1/request.api";
constexpr std::string_view kLiveUrl = "https://api.authorize.net/xml/v1/request.api";

constexpr long kRequestTimeoutMilliseconds = 30000;
constexpr long kConnectTimeoutMilliseconds = 10000;

// What the hosted form's nonce is called, for a card from Accept.js or AcceptUI.
constexpr std::string_view kNonceDescriptor = "COMMON.ACCEPT.INAPP.PAYMENT";

// Authorize.Net's limits on the free text we send.
constexpr size_t kMaxMerchantCustomerIdLength = 20;
constexpr size_t kMaxDescriptionLength = 255;

// ---- JSON reading ---------------------------------------------------------

const Json::Value* Child(const Json::Value& json, std::string_view key) {
    const Json::Value* child = nullptr;
    if (json.HasChild(key, &child) && !child->IsNull()) {
        return child;
    }
    return nullptr;
}

std::string StringOf(const Json::Value& json, std::string_view key) {
    const Json::Value* child = Child(json, key);
    return child == nullptr ? std::string() : child->ToSimpleString();
}

// The first element of an array child, or the child itself when Authorize.Net
// sent a single object where the schema allows a list.
const Json::Value* First(const Json::Value& json, std::string_view key) {
    const Json::Value* child = Child(json, key);
    if (child == nullptr) return nullptr;
    if (child->IsArray()) return child->GetArray().empty() ? nullptr : &child->GetArray().front();
    return child->HasChildren() ? child : nullptr;
}

// An amount Authorize.Net wrote as a string ("25.00") or as a number (25).
std::optional<int64_t> CentsOf(const Json::Value& json, std::string_view key, const std::string& currency) {
    const Json::Value* child = Child(json, key);
    if (child == nullptr) return std::nullopt;
    if (child->Is<double>()) {
        return static_cast<int64_t>(std::llround(child->Get<double>() * 100.0));
    }
    if (child->Is<int64_t>()) {
        return child->Get<int64_t>() * 100;
    }
    return Payments::ParseDecimalAmount(child->ToSimpleString(), currency);
}

Json::Value ParseBody(std::string body) {
    // Authorize.Net's JSON answers begin with a UTF-8 byte-order mark.
    if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
        static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF) {
        body.erase(0, 3);
    }
    try {
        return Json::Value::FromText(body);
    } catch (const std::exception&) {
        return Json::Value(Json::JsonObject{});
    }
}

std::string Upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string Truncate(const std::string& text, size_t length) {
    return text.size() <= length ? text : text.substr(0, length);
}

// ---- Authorize.Net's words onto ours --------------------------------------

// Square's names for the card brands, which the app shows and stores.
std::string CardBrand(const std::string& cardType) {
    if (cardType == "Visa") return "VISA";
    if (cardType == "MasterCard") return "MASTERCARD";
    if (cardType == "AmericanExpress") return "AMERICAN_EXPRESS";
    if (cardType == "Discover") return "DISCOVER";
    if (cardType == "DinersClub") return "DISCOVER_DINERS";
    if (cardType == "JCB") return "JCB";
    return cardType.empty() ? "OTHER_BRAND" : Upper(cardType);
}

// The reasons Authorize.Net gives, with a response code 3 ("error"), when it
// is the card that is wrong rather than our request. (Response code 2 is
// always a decline.)
bool IsCardRefusal(const std::string& errorCode) {
    static const std::set<std::string> refusals = {
        "2", "3", "4", "6", "7", "8", "17", "27", "28", "37", "44", "45", "65", "78",
        "127", "128", "141", "145", "165", "252", "253",
    };
    return refusals.count(errorCode) > 0;
}

// The id in "A duplicate record with ID 1234 already exists."
std::string IdFromDuplicateText(const std::string& text) {
    const std::string marker = "ID ";
    size_t at = text.find(marker);
    if (at == std::string::npos) return {};
    at += marker.size();
    size_t end = at;
    while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end]))) ++end;
    return text.substr(at, end - at);
}

struct Failure {
    std::string code;
    std::string text;
};

// E00039: the profile is already there. It is still an invalid request to
// anyone who doesn't care, but keeps the answer's body: for a duplicate payment
// profile the existing id is in the body's `customerPaymentProfileId`, not in
// the message text ("A duplicate customer payment profile already exists.").
class DuplicateRecordException : public Payments::InvalidRequestException {
public:
    DuplicateRecordException(std::string code, std::string detail, Json::Value body)
        : Payments::InvalidRequestException(std::move(code), std::move(detail))
        , body_(std::move(body)) {}

    const Json::Value& GetBody() const { return body_; }

private:
    Json::Value body_;
};

// The first message of `messages`, whose resultCode isn't "Ok".
Failure FirstMessage(const Json::Value& body) {
    Failure failure{"api_error", "Authorize.Net returned an error."};
    const Json::Value* messages = Child(body, "messages");
    if (messages == nullptr) return failure;
    if (const Json::Value* message = First(*messages, "message")) {
        if (!StringOf(*message, "code").empty()) failure.code = StringOf(*message, "code");
        if (!StringOf(*message, "text").empty()) failure.text = StringOf(*message, "text");
    }
    return failure;
}

// A transaction's own first error, when it has one.
std::optional<Failure> TransactionError(const Json::Value& transaction) {
    if (const Json::Value* error = First(transaction, "errors")) {
        return Failure{StringOf(*error, "errorCode"), StringOf(*error, "errorText")};
    }
    if (const Json::Value* message = First(transaction, "messages")) {
        return Failure{StringOf(*message, "code"), StringOf(*message, "description")};
    }
    return std::nullopt;
}

// Throws unless Authorize.Net said the call worked.
void ThrowIfFailed(int statusCode, const Json::Value& body) {
    if (statusCode == 429) {
        throw Payments::RateLimitException("Authorize.Net says there are too many requests.");
    }
    if (statusCode >= 500) {
        throw Payments::ServerException("http_" + std::to_string(statusCode), "Authorize.Net is not answering.");
    }
    if (statusCode >= 400) {
        throw Payments::InvalidRequestException("http_" + std::to_string(statusCode), "Authorize.Net refused the request.");
    }

    // A charge says why it failed in the transaction, and its words are the
    // more exact: "This transaction has been declined." beats "The
    // transaction was unsuccessful."
    if (const Json::Value* transaction = Child(body, "transactionResponse")) {
        const std::string responseCode = StringOf(*transaction, "responseCode");
        if (responseCode == "2" || responseCode == "3") {
            std::optional<Failure> error = TransactionError(*transaction);
            Failure failure = error.value_or(FirstMessage(body));
            if (responseCode == "2" || IsCardRefusal(failure.code)) {
                throw Payments::PaymentDeclinedException(failure.code, failure.text);
            }
            throw Payments::InvalidRequestException(failure.code, failure.text);
        }
    }

    const Json::Value* messages = Child(body, "messages");
    if (messages == nullptr) {
        throw Payments::ServerException("bad_response", "Authorize.Net's answer could not be read.");
    }
    if (StringOf(*messages, "resultCode") == "Ok") return;

    const Failure failure = FirstMessage(body);
    static const std::set<std::string> authentication = {
        "E00006", "E00007", "E00008", "E00009", "E00010", "E00011"};
    if (authentication.count(failure.code) > 0) {
        throw Payments::AuthenticationException(failure.code, failure.text);
    }
    if (failure.code == "E00001") {
        throw Payments::ServerException(failure.code, failure.text);
    }
    if (failure.code == "E00053") {
        throw Payments::RateLimitException(failure.text);
    }
    if (failure.code == "E00027") {
        // A card that failed the check made when it was saved. Its reason is in
        // the check's own answer: "3,1,8,The credit card has expired.,...".
        std::string reason = failure.text;
        const std::string direct = StringOf(body, "validationDirectResponse");
        size_t commas = 0, at = 0;
        while (commas < 3 && (at = direct.find(',', at)) != std::string::npos) { ++commas; ++at; }
        if (commas == 3) {
            const size_t end = direct.find(',', at);
            const std::string text = direct.substr(at, end == std::string::npos ? end : end - at);
            if (!text.empty()) reason = text;
        }
        throw Payments::PaymentDeclinedException(failure.code, reason);
    }
    if (failure.code == "E00039") {
        throw DuplicateRecordException(failure.code, failure.text, body);
    }
    throw Payments::InvalidRequestException(failure.code, failure.text);
}

// ---- The client -----------------------------------------------------------

class AuthorizeNetClientImpl : public Payments::ProcessorClient {
public:
    AuthorizeNetClientImpl(
        Http::HttpClientPtr httpClient, std::string apiLoginId, std::string transactionKey,
        Payments::Mode mode)
        : http_(std::move(httpClient))
        , apiLoginId_(std::move(apiLoginId))
        , transactionKey_(std::move(transactionKey))
        , url_(AuthorizeNetUrl(mode)) {}

    Payments::Processor GetProcessor() const override { return Payments::Processor::AuthorizeNet; }

    Payments::PaymentResult CreatePayment(
        const std::string& sourceId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& /*idempotencyKey*/,
        const std::string& note,
        const std::string& customerId,
        const Payments::RetryPolicy& /*retryPolicy*/,
        bool /*offSession*/) override {
        const std::string code = Upper(currency);
        OrderedObject transaction;
        transaction.Add("transactionType", "authCaptureTransaction")
            .Add("amount", Payments::FormatDecimalAmount(amountCents, code));

        if (customerId.empty()) {
            if (sourceId.empty()) {
                throw Payments::InvalidRequestException(
                    "invalid_source", "A card source from Authorize.Net is a payment nonce.", "source");
            }
            OrderedObject opaque;
            opaque.Add("dataDescriptor", kNonceDescriptor).Add("dataValue", sourceId);
            OrderedObject creditSource;
            creditSource.AddObject("opaqueData", opaque);
            transaction.AddObject("payment", creditSource);
        } else {
            const SavedCard card = ResolveSavedCard(sourceId, customerId);
            OrderedObject paymentProfile;
            paymentProfile.Add("paymentProfileId", card.paymentProfileId);
            OrderedObject profile;
            profile.Add("customerProfileId", card.customerProfileId)
                .AddObject("paymentProfile", paymentProfile);
            transaction.AddObject("profile", profile);
        }
        if (!note.empty()) {
            OrderedObject order;
            order.Add("description", Truncate(note, kMaxDescriptionLength));
            transaction.AddObject("order", order);
        }

        OrderedObject request = NewRequest();
        request.AddObject("transactionRequest", transaction);
        // Sent once: see the header.
        Json::Value answer = Call("createTransactionRequest", request, /*retries=*/0);

        const Json::Value* response = Child(answer, "transactionResponse");
        Payments::PaymentResult result;
        result.paymentId = response == nullptr ? "" : StringOf(*response, "transId");
        // 1 is approved and captured; 4 is held for the studio to review.
        const std::string responseCode = response == nullptr ? "" : StringOf(*response, "responseCode");
        result.status = responseCode == "1" ? "COMPLETED" : (responseCode == "4" ? "PENDING" : "FAILED");
        result.amountCents = amountCents;
        result.currency = code;
        result.rawJson = answer.ToString();
        return result;
    }

    Payments::CustomerResult CreateCustomer(
        const std::string& idempotencyKey,
        const std::string& /*email*/,
        const std::string& firstName,
        const std::string& lastName) override {
        if (sodium_init() < 0) {
            throw Payments::ServerException("crypto_unavailable", "Could not make a customer id.");
        }
        unsigned char digest[16];
        crypto_generichash(
            digest, sizeof(digest), reinterpret_cast<const unsigned char*>(idempotencyKey.data()),
            idempotencyKey.size(), nullptr, 0);
        char hex[sizeof(digest) * 2 + 1];
        sodium_bin2hex(hex, sizeof(hex), digest, sizeof(digest));
        const std::string unique(hex);

        std::string name = firstName;
        if (!name.empty() && !lastName.empty()) name += " ";
        name += lastName;
        // Both are unique to the key, so a "duplicate" answer can only mean this
        // same call was made before.
        OrderedObject profile;
        profile.Add("merchantCustomerId", unique.substr(0, kMaxMerchantCustomerIdLength))
            .Add("description", Truncate(name + (name.empty() ? "" : " ") + "(" + unique.substr(0, 12) + ")",
                                        kMaxDescriptionLength));
        OrderedObject request = NewRequest();
        request.AddObject("profile", profile);

        Json::Value answer = CallAllowingDuplicate("createCustomerProfileRequest", request, "customerProfileId");
        return {StringOf(answer, "customerProfileId"), answer.ToString()};
    }

    Payments::CustomerResult GetCustomer(const std::string& customerId) override {
        OrderedObject request = NewRequest();
        request.Add("customerProfileId", customerId);
        Json::Value answer = Call("getCustomerProfileRequest", request, kReadRetries);
        const Json::Value* profile = Child(answer, "profile");
        const std::string id = profile == nullptr ? "" : StringOf(*profile, "customerProfileId");
        return {id.empty() ? customerId : id, answer.ToString()};
    }

    Payments::CardSetup BeginCardSave(
        const std::string& /*idempotencyKey*/, const std::string& /*customerId*/) override {
        // AcceptUI makes the nonce in the browser without asking the server.
        return {};
    }

    Payments::CardResult CreateCard(
        const std::string& /*idempotencyKey*/,
        const std::string& sourceId,
        const std::string& customerId) override {
        if (customerId.empty()) {
            throw Payments::InvalidRequestException(
                "invalid_customer", "A card is saved under a customer profile.", "customer");
        }
        if (sourceId.empty()) {
            throw Payments::InvalidRequestException(
                "invalid_source", "A card source from Authorize.Net is a payment nonce.", "source");
        }
        OrderedObject opaque;
        opaque.Add("dataDescriptor", kNonceDescriptor).Add("dataValue", sourceId);
        OrderedObject payment;
        payment.AddObject("opaqueData", opaque);
        OrderedObject paymentProfile;
        paymentProfile.AddObject("payment", payment);
        OrderedObject request = NewRequest();
        request.Add("customerProfileId", customerId)
            .AddObject("paymentProfile", paymentProfile)
            // Authorize.Net checks the card with the bank before it keeps it.
            .Add("validationMode", "liveMode");

        Json::Value created =
            CallAllowingDuplicate("createCustomerPaymentProfileRequest", request, "customerPaymentProfileId");
        const std::string paymentProfileId = StringOf(created, "customerPaymentProfileId");

        OrderedObject read = NewRequest();
        read.Add("customerProfileId", customerId)
            .Add("customerPaymentProfileId", paymentProfileId)
            .AddBool("unmaskExpirationDate", true);
        Json::Value answer = Call("getCustomerPaymentProfileRequest", read, kReadRetries);
        const Json::Value* profile = Child(answer, "paymentProfile");
        Payments::CardInfo info = profile == nullptr
            ? Payments::CardInfo{}
            : ParseCard(*profile, customerId);
        if (info.cardId.empty()) info.cardId = CardId(customerId, paymentProfileId);
        return {info.cardId, info.brand, info.last4, info.expMonth, info.expYear, answer.ToString()};
    }

    std::vector<Payments::CardInfo> ListCards(const std::string& customerId) override {
        OrderedObject request = NewRequest();
        request.Add("customerProfileId", customerId).AddBool("unmaskExpirationDate", true);
        Json::Value answer = Call("getCustomerProfileRequest", request, kReadRetries);

        std::vector<Payments::CardInfo> cards;
        const Json::Value* profile = Child(answer, "profile");
        if (profile == nullptr) return cards;
        const Json::Value* profiles = Child(*profile, "paymentProfiles");
        if (profiles == nullptr) return cards;
        auto add = [&](const Json::Value& paymentProfile) {
            const Json::Value* payment = Child(paymentProfile, "payment");
            // A bank account is a payment profile too; it isn't a card.
            if (payment == nullptr || Child(*payment, "creditCard") == nullptr) return;
            cards.push_back(ParseCard(paymentProfile, customerId));
        };
        if (profiles->IsArray()) {
            for (const Json::Value& paymentProfile : profiles->GetArray()) add(paymentProfile);
        } else if (profiles->HasChildren()) {
            add(*profiles);
        }
        return cards;
    }

    void DisableCard(const std::string& cardId) override {
        const size_t at = cardId.find(kCardIdSeparator);
        if (at == std::string::npos || at == 0 || at + 1 >= cardId.size()) {
            throw Payments::InvalidRequestException(
                "invalid_card_id",
                "An Authorize.Net card's id is its customer profile and payment profile joined by a colon.",
                "card");
        }
        OrderedObject request = NewRequest();
        request.Add("customerProfileId", cardId.substr(0, at))
            .Add("customerPaymentProfileId", cardId.substr(at + 1));
        Call("deleteCustomerPaymentProfileRequest", request, kReadRetries);
    }

    Payments::RefundResult RefundPayment(
        const std::string& paymentId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& /*idempotencyKey*/,
        const std::string& /*reason*/,
        const Payments::RetryPolicy& /*retryPolicy*/) override {
        const std::string code = Upper(currency);

        // What state is the payment in? The batch it's in closes once a day, and
        // until then it can only be voided.
        OrderedObject details = NewRequest();
        details.Add("transId", paymentId);
        Json::Value found = Call("getTransactionDetailsRequest", details, kReadRetries);
        const Json::Value* original = Child(found, "transaction");
        if (original == nullptr) {
            throw Payments::InvalidRequestException(
                "transaction_not_found", "Authorize.Net has no such payment.", "payment");
        }
        const std::string status = StringOf(*original, "transactionStatus");
        std::optional<int64_t> originalCents = CentsOf(*original, "settleAmount", code);
        if (!originalCents.has_value() || *originalCents == 0) originalCents = CentsOf(*original, "authAmount", code);

        OrderedObject transaction;
        if (status == "authorizedPendingCapture" || status == "capturedPendingSettlement") {
            if (originalCents.has_value() && amountCents != *originalCents) {
                throw Payments::InvalidRequestException(
                    "partial_refund_before_settlement",
                    "Part of a payment can't be refunded until the day's batch settles. "
                    "Refund all of it now, or the part after it settles.",
                    "amount");
            }
            transaction.Add("transactionType", "voidTransaction").Add("refTransId", paymentId);
        } else if (status == "settledSuccessfully") {
            // A refund names the card by its last four digits.
            std::string last4;
            if (const Json::Value* payment = Child(*original, "payment")) {
                if (const Json::Value* card = Child(*payment, "creditCard")) {
                    const std::string number = StringOf(*card, "cardNumber");
                    last4 = number.size() >= 4 ? number.substr(number.size() - 4) : number;
                }
            }
            if (last4.empty()) {
                throw Payments::InvalidRequestException(
                    "not_a_card_payment", "Only a card payment can be refunded here.", "payment");
            }
            OrderedObject card;
            card.Add("cardNumber", last4).Add("expirationDate", "XXXX");
            OrderedObject creditCard;
            creditCard.AddObject("creditCard", card);
            transaction.Add("transactionType", "refundTransaction")
                .Add("amount", Payments::FormatDecimalAmount(amountCents, code))
                .AddObject("payment", creditCard)
                .Add("refTransId", paymentId);
        } else {
            throw Payments::InvalidRequestException(
                "not_refundable", "That payment can't be refunded: it is " + status + ".", "payment");
        }

        OrderedObject request = NewRequest();
        request.AddObject("transactionRequest", transaction);
        // Sent once: see the header.
        Json::Value answer = Call("createTransactionRequest", request, /*retries=*/0);

        const Json::Value* response = Child(answer, "transactionResponse");
        Payments::RefundResult result;
        result.refundId = response == nullptr ? "" : StringOf(*response, "transId");
        result.status = (response != nullptr && StringOf(*response, "responseCode") == "4") ? "PENDING" : "COMPLETED";
        result.amountCents = amountCents;
        result.currency = code;
        result.rawJson = answer.ToString();
        return result;
    }

    Payments::ConnectionResult TestConnection() override {
        Payments::ConnectionResult result;
        try {
            Call("authenticateTestRequest", NewRequest(), /*retries=*/0);
            result.ok = true;
        } catch (const Payments::ProcessorException& e) {
            result.ok = false;
            result.error = e.GetDetail();
        } catch (const Payments::NetworkException& e) {
            result.ok = false;
            result.error = std::string("Could not reach Authorize.Net: ") + e.what();
        }
        return result;
    }

private:
    static constexpr int kReadRetries = 3;

    struct SavedCard {
        std::string customerProfileId;
        std::string paymentProfileId;
    };

    static std::string CardId(const std::string& customerProfileId, const std::string& paymentProfileId) {
        return customerProfileId + kCardIdSeparator + paymentProfileId;
    }

    // The card a renewal charges: a joined id (which must be this customer's) or
    // a bare payment profile id under `customerId`.
    static SavedCard ResolveSavedCard(const std::string& cardId, const std::string& customerId) {
        if (cardId.empty()) {
            throw Payments::InvalidRequestException(
                "invalid_source", "A saved Authorize.Net card has an id.", "source");
        }
        const size_t at = cardId.find(kCardIdSeparator);
        if (at == std::string::npos) {
            return {customerId, cardId};
        }
        SavedCard card{cardId.substr(0, at), cardId.substr(at + 1)};
        if (card.customerProfileId != customerId) {
            throw Payments::InvalidRequestException(
                "customer_mismatch", "That card belongs to a different customer.", "customer");
        }
        if (card.paymentProfileId.empty()) {
            throw Payments::InvalidRequestException(
                "invalid_source", "A saved Authorize.Net card has an id.", "source");
        }
        return card;
    }

    static Payments::CardInfo ParseCard(const Json::Value& paymentProfile, const std::string& customerProfileId) {
        Payments::CardInfo info;
        const std::string paymentProfileId = StringOf(paymentProfile, "customerPaymentProfileId");
        info.cardId = paymentProfileId.empty() ? "" : CardId(customerProfileId, paymentProfileId);
        const Json::Value* payment = Child(paymentProfile, "payment");
        const Json::Value* card = payment == nullptr ? nullptr : Child(*payment, "creditCard");
        if (card != nullptr) {
            const std::string number = StringOf(*card, "cardNumber");
            info.last4 = number.size() >= 4 ? number.substr(number.size() - 4) : number;
            info.brand = CardBrand(StringOf(*card, "cardType"));
            // "2029-04" once unmasked; "XXXX" if Authorize.Net won't say.
            const std::string expiry = StringOf(*card, "expirationDate");
            if (expiry.size() >= 7 && expiry[4] == '-') {
                info.expYear = std::atoll(expiry.substr(0, 4).c_str());
                info.expMonth = std::atoll(expiry.substr(5, 2).c_str());
            }
        }
        // A payment profile that is listed can be charged.
        info.enabled = true;
        return info;
    }

    // `{"merchantAuthentication": {...}` first, as every request begins.
    OrderedObject NewRequest() const {
        OrderedObject authentication;
        authentication.Add("name", apiLoginId_).Add("transactionKey", transactionKey_);
        OrderedObject request;
        request.AddObject("merchantAuthentication", authentication);
        return request;
    }

    // Authorize.Net answers a profile it already made with E00039 and the id,
    // in the message for a customer profile and in the body for a payment profile.
    // For a call made again with the same key that is the answer wanted.
    Json::Value CallAllowingDuplicate(
        const std::string& rootName, const OrderedObject& request, const std::string& idField) {
        try {
            return Call(rootName, request, kReadRetries);
        } catch (const DuplicateRecordException& e) {
            std::string id = StringOf(e.GetBody(), idField);
            if (id.empty()) id = IdFromDuplicateText(e.GetDetail());
            if (id.empty()) throw;
            return Json::Value(Json::JsonObject{
                {idField, Json::Value(id)},
                {"duplicate", Json::Value(true)},
            });
        }
    }

    // One call, retried on a rate limit, an Authorize.Net 5xx or a lost
    // connection up to `retries` times.
    Json::Value Call(const std::string& rootName, const OrderedObject& request, int retries) {
        const std::string body = "{" + JsonQuote(rootName) + ":" + request.ToString() + "}";
        Payments::RetryPolicy policy = Payments::RetryPolicy::Default();
        policy.maxRetries = retries;

        int attempt = 0;
        while (true) {
            try {
                Http::HttpRequest http;
                http.url = std::string(url_);
                http.method = "POST";
                http.body = body;
                http.timeoutMilliseconds = kRequestTimeoutMilliseconds;
                http.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
                http.headers = {
                    {"Content-Type", "application/json"},
                    {"Accept", "application/json"},
                };
                Http::HttpResponse response;
                try {
                    response = http_->Execute(http);
                } catch (const std::exception& e) {
                    throw Payments::NetworkException(e.what());
                }
                Json::Value answer = ParseBody(response.body);
                ThrowIfFailed(response.statusCode, answer);
                return answer;
            } catch (const Payments::NetworkException&) {
                if (attempt >= policy.maxRetries) throw;
            } catch (const Payments::RateLimitException&) {
                if (attempt >= policy.maxRetries) throw;
            } catch (const Payments::ServerException&) {
                if (attempt >= policy.maxRetries) throw;
            }
            std::this_thread::sleep_for(Payments::BackoffDelay(attempt, policy));
            ++attempt;
        }
    }

    Http::HttpClientPtr http_;
    std::string apiLoginId_;
    std::string transactionKey_;
    std::string url_;
};

}  // namespace

std::string_view AuthorizeNetUrl(Payments::Mode mode) {
    return mode == Payments::Mode::Live ? kLiveUrl : kSandboxUrl;
}

Payments::ProcessorClientPtr MakeAuthorizeNetClient(
    Http::HttpClientPtr httpClient,
    std::string apiLoginId,
    std::string transactionKey,
    Payments::Mode mode) {
    return std::make_shared<AuthorizeNetClientImpl>(
        std::move(httpClient), std::move(apiLoginId), std::move(transactionKey), mode);
}

}  // namespace AuthorizeNet
