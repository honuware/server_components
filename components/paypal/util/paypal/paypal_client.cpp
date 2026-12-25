#include "paypal_client.h"

#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <mutex>
#include <set>
#include <thread>

#include "util/json_value.h"
#include "util/payments/decimal_amount.h"

namespace PayPal {

namespace {

constexpr std::string_view kSandboxBaseUrl = "https://api-m.sandbox.paypal.com";
constexpr std::string_view kLiveBaseUrl = "https://api-m.paypal.com";

constexpr long kRequestTimeoutMilliseconds = 30000;
constexpr long kConnectTimeoutMilliseconds = 10000;

// A token is dropped this long before PayPal says it runs out, so a request
// that is on its way when it expires doesn't carry a dead one.
constexpr std::chrono::seconds kTokenSafetyMargin{60};
// PayPal's own limits on the free text we send.
constexpr size_t kMaxDescriptionLength = 127;
constexpr size_t kMaxNoteToPayerLength = 255;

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

int64_t IntOf(const Json::Value& json, std::string_view key) {
    const Json::Value* child = Child(json, key);
    if (child == nullptr) return 0;
    if (child->Is<int64_t>()) return child->Get<int64_t>();
    if (child->Is<double>()) return static_cast<int64_t>(child->Get<double>());
    return 0;
}

// The first element of an array child, or nullptr.
const Json::Value* First(const Json::Value& json, std::string_view key) {
    const Json::Value* array = Child(json, key);
    if (array == nullptr || !array->IsArray() || array->GetArray().empty()) return nullptr;
    return &array->GetArray().front();
}

// What PayPal answered. An answer that isn't a JSON object reads as an empty one,
// except a success to a request that changes something: whether it was done is
// then unknown, so it counts as a try nobody answered. A 204 (a deleted
// card) has no body to read.
Json::Value ParseAnswer(const Http::HttpResponse& response, bool changesSomething) {
    try {
        Json::Value body = Json::Value::FromText(response.body);
        if (body.HasChildren()) return body;
    } catch (const std::exception&) {
        // Not JSON: handled below, like JSON that isn't an object.
    }
    if (changesSomething && response.statusCode < 400 && response.statusCode != 204) {
        throw Payments::ServerException("invalid_response", "PayPal's answer could not be read.");
    }
    return Json::Value(Json::JsonObject{});
}

std::string Upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string Truncate(const std::string& text, size_t length) {
    return text.size() <= length ? text : text.substr(0, length);
}

std::string PercentEncode(std::string_view text) {
    static const char* hex = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char character : text) {
        const bool unreserved = (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_' || character == '.' || character == '~';
        if (unreserved) {
            encoded.push_back(static_cast<char>(character));
        } else {
            encoded.push_back('%');
            encoded.push_back(hex[character >> 4]);
            encoded.push_back(hex[character & 0x0F]);
        }
    }
    return encoded;
}

std::string Base64(std::string_view text) {
    std::string encoded(sodium_base64_ENCODED_LEN(text.size(), sodium_base64_VARIANT_ORIGINAL), '\0');
    sodium_bin2base64(
        encoded.data(), encoded.size(), reinterpret_cast<const unsigned char*>(text.data()),
        text.size(), sodium_base64_VARIANT_ORIGINAL);
    // The buffer holds the terminating NUL too.
    encoded.resize(std::char_traits<char>::length(encoded.c_str()));
    return encoded;
}

// ---- PayPal's words onto ours ---------------------------------------------

std::string CaptureStatus(const std::string& paypalStatus) {
    if (paypalStatus == "COMPLETED") return "COMPLETED";
    if (paypalStatus == "PENDING") return "PENDING";
    return "FAILED";
}

std::string RefundStatus(const std::string& paypalStatus) {
    if (paypalStatus == "COMPLETED") return "COMPLETED";
    if (paypalStatus == "PENDING") return "PENDING";
    if (paypalStatus == "CANCELLED") return "CANCELED";
    return "FAILED";
}

// Square's names for the card brands, which the app shows and stores.
std::string CardBrand(const std::string& paypalBrand) {
    if (paypalBrand == "AMEX") return "AMERICAN_EXPRESS";
    if (paypalBrand == "DINERS") return "DISCOVER_DINERS";
    if (paypalBrand == "CHINA_UNION_PAY") return "CHINA_UNIONPAY";
    return paypalBrand.empty() ? "OTHER_BRAND" : paypalBrand;
}

// The reasons PayPal gives when it is the card that was refused, not our
// request. The customer can try another card.
bool IsDeclineIssue(const std::string& issue) {
    static const std::set<std::string> declines = {
        "INSTRUMENT_DECLINED", "TRANSACTION_REFUSED", "PAYER_CANNOT_PAY",
        "PAYER_ACCOUNT_LOCKED_OR_CLOSED", "PAYER_ACCOUNT_RESTRICTED",
        "TRANSACTION_LIMIT_EXCEEDED", "CARD_EXPIRED", "INVALID_SECURITY_CODE",
        "CARD_TYPE_NOT_SUPPORTED", "CREDIT_CARD_REFUSED", "CREDIT_CARD_CVV_CHECK_FAILED",
        "PAYMENT_DENIED", "CARD_NOT_SUPPORTED",
    };
    return declines.count(issue) > 0;
}

[[noreturn]] void ThrowPayPalError(int statusCode, const Json::Value& body) {
    // PayPal's errors come in two shapes: {name, message, details[]} from the
    // REST APIs, and {error, error_description} from the OAuth endpoint.
    std::string name = StringOf(body, "name");
    std::string message = StringOf(body, "message");
    std::string issue;
    std::string field;
    if (const Json::Value* detail = First(body, "details")) {
        issue = StringOf(*detail, "issue");
        field = StringOf(*detail, "field");
        const std::string description = StringOf(*detail, "description");
        if (!description.empty()) {
            message = message.empty() ? description : message + " " + description;
        }
    }
    if (name.empty()) name = StringOf(body, "error");
    if (message.empty()) message = StringOf(body, "error_description");
    if (message.empty()) message = "PayPal returned an error.";
    const std::string code = !issue.empty() ? issue : (!name.empty() ? name : "api_error");

    if (statusCode == 401 || statusCode == 403) {
        // 401: PayPal doesn't know the credentials or the token. 403: they are
        // good, but not allowed this (an account PayPal hasn't approved for
        // card payments is one). The message says which, in PayPal's words.
        throw Payments::AuthenticationException(code, message);
    }
    if (statusCode == 429) {
        throw Payments::RateLimitException(message);
    }
    if (statusCode >= 500) {
        throw Payments::ServerException(code, message);
    }
    if (IsDeclineIssue(issue)) {
        throw Payments::PaymentDeclinedException(issue, message);
    }
    if (issue == "PAYER_ACTION_REQUIRED") {
        throw Payments::PaymentDeclinedException(
            "authentication_required",
            "This card needs the customer to confirm the payment with their bank.");
    }
    throw Payments::InvalidRequestException(code, message, field);
}

// ---- The client -----------------------------------------------------------

class PayPalClientImpl : public Payments::ProcessorClient, public PayPalExtras {
public:
    PayPalClientImpl(
        Http::HttpClientPtr httpClient, std::string clientId, std::string clientSecret,
        Payments::Mode mode, Clock clock)
        : http_(std::move(httpClient))
        , clientId_(std::move(clientId))
        , clientSecret_(std::move(clientSecret))
        , baseUrl_(PayPalBaseUrl(mode))
        , clock_(clock ? std::move(clock) : Clock([] { return std::chrono::steady_clock::now(); })) {}

    Payments::Processor GetProcessor() const override { return Payments::Processor::PayPal; }

    OrderResult CreateOrder(
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note) override {
        Json::Value order = Post(
            "/v2/checkout/orders", OrderBody(amountCents, Upper(currency), note, nullptr),
            idempotencyKey, Payments::RetryPolicy::Default());
        return {StringOf(order, "id"), StringOf(order, "status"), order.ToString()};
    }

    Payments::PaymentResult CreatePayment(
        const std::string& sourceId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note,
        const std::string& customerId,
        const Payments::RetryPolicy& retryPolicy,
        bool offSession) override {
        const std::string code = Upper(currency);
        if (customerId.empty()) {
            return CaptureApprovedOrder(sourceId, amountCents, code, idempotencyKey, retryPolicy);
        }

        // A saved card: the order is made and captured in the one call. The
        // stored-credential flags tell the card network who started it.
        Json::Value storedCredential(Json::JsonObject{
            {"payment_initiator", Json::Value(std::string(offSession ? "MERCHANT" : "CUSTOMER"))},
            {"payment_type", Json::Value(std::string(offSession ? "RECURRING" : "UNSCHEDULED"))},
            {"usage", Json::Value(std::string("SUBSEQUENT"))},
        });
        Json::Value card(Json::JsonObject{
            {"vault_id", Json::Value(sourceId)},
            {"stored_credential", storedCredential},
        });
        Json::Value paymentSource(Json::JsonObject{{"card", card}});
        Json::Value order = Post(
            "/v2/checkout/orders", OrderBody(amountCents, code, note, &paymentSource), idempotencyKey,
            retryPolicy);

        std::string status = StringOf(order, "status");
        if (status == "APPROVED") {
            // Made and approved but not yet captured.
            order = Post(
                "/v2/checkout/orders/" + PercentEncode(StringOf(order, "id")) + "/capture",
                Json::Value(Json::JsonObject{}), idempotencyKey + "-capture", retryPolicy);
        }
        return ResultOfOrder(order, amountCents, code);
    }

    Payments::CustomerResult CreateCustomer(
        const std::string& idempotencyKey,
        const std::string& email,
        const std::string& firstName,
        const std::string& lastName) override {
        // No call: PayPal makes its own customer when the first card is saved.
        // What we keep is an id of our own, the same for the same key, which
        // BeginCardSave sends as the merchant's id for the customer.
        if (sodium_init() < 0) {
            throw Payments::ServerException("crypto_unavailable", "Could not make a customer id.");
        }
        unsigned char digest[16];
        crypto_generichash(
            digest, sizeof(digest), reinterpret_cast<const unsigned char*>(idempotencyKey.data()),
            idempotencyKey.size(), nullptr, 0);
        char hex[sizeof(digest) * 2 + 1];
        sodium_bin2hex(hex, sizeof(hex), digest, sizeof(digest));

        Json::Value raw(Json::JsonObject{
            {"merchant_customer_id", Json::Value(std::string(kMerchantCustomerPrefix) + hex)},
            {"email", Json::Value(email)},
            {"name", Json::Value(firstName + (lastName.empty() ? "" : " ") + lastName)},
        });
        return {std::string(kMerchantCustomerPrefix) + hex, raw.ToString()};
    }

    Payments::CustomerResult GetCustomer(const std::string& customerId) override {
        // PayPal has nothing to read: a customer is only the cards saved under
        // the id.
        Json::Value raw(Json::JsonObject{{"id", Json::Value(customerId)}});
        return {customerId, raw.ToString()};
    }

    Payments::CardSetup BeginCardSave(
        const std::string& idempotencyKey, const std::string& customerId) override {
        Json::JsonObject card{{"verification_method", Json::Value(std::string("SCA_WHEN_REQUIRED"))}};
        Json::JsonObject body{
            {"payment_source", Json::Value(Json::JsonObject{{"card", Json::Value(card)}})}};
        if (!customerId.empty()) {
            Json::JsonObject customer;
            if (IsMerchantCustomerId(customerId)) {
                customer["merchant_customer_id"] = Json::Value(customerId);
            } else {
                customer["id"] = Json::Value(customerId);
            }
            body["customer"] = Json::Value(customer);
        }
        Json::Value setup = Post(
            "/v3/vault/setup-tokens", Json::Value(body), idempotencyKey,
            Payments::RetryPolicy::Default());
        // Card Fields' createVaultSetupToken wants only the id: PayPal's own
        // iframe attaches the card to it, so there is no client secret.
        return {StringOf(setup, "id"), ""};
    }

    Payments::CardResult CreateCard(
        const std::string& idempotencyKey,
        const std::string& sourceId,
        const std::string& customerId) override {
        if (sourceId.empty()) {
            throw Payments::InvalidRequestException(
                "invalid_source", "A card source from PayPal is a vault setup token id.", "source");
        }
        Json::Value token(Json::JsonObject{
            {"id", Json::Value(sourceId)},
            {"type", Json::Value(std::string("SETUP_TOKEN"))},
        });
        Json::Value body(Json::JsonObject{
            {"payment_source", Json::Value(Json::JsonObject{{"token", token}})}});
        Json::Value saved = Post(
            "/v3/vault/payment-tokens", body, idempotencyKey, Payments::RetryPolicy::Default());

        // A setup token made for one customer can't be saved under another.
        if (!customerId.empty()) {
            const Json::Value* customer = Child(saved, "customer");
            const std::string paypalId = customer == nullptr ? "" : StringOf(*customer, "id");
            const std::string merchantId = customer == nullptr ? "" : StringOf(*customer, "merchant_customer_id");
            const bool mismatch = IsMerchantCustomerId(customerId)
                ? (!merchantId.empty() && merchantId != customerId)
                : (!paypalId.empty() && paypalId != customerId);
            if (mismatch) {
                DisableCard(StringOf(saved, "id"));
                throw Payments::InvalidRequestException(
                    "customer_mismatch", "That card was set up for a different customer.", "customer");
            }
        }

        Payments::CardInfo info = ParseCard(saved);
        return {info.cardId, info.brand, info.last4, info.expMonth, info.expYear, saved.ToString()};
    }

    std::vector<Payments::CardInfo> ListCards(const std::string& customerId) override {
        if (IsMerchantCustomerId(customerId)) {
            throw Payments::InvalidRequestException(
                "customer_not_listable",
                "PayPal lists a customer's cards by its own customer id, which the studio "
                "doesn't have until a card is saved.",
                "customer");
        }
        Json::Value list = Get(
            "/v3/vault/payment-tokens?page_size=20&customer_id=" + PercentEncode(customerId),
            Payments::RetryPolicy::Default());
        std::vector<Payments::CardInfo> cards;
        const Json::Value* tokens = Child(list, "payment_tokens");
        if (tokens == nullptr || !tokens->IsArray()) return cards;
        for (const Json::Value& token : tokens->GetArray()) {
            const Json::Value* source = Child(token, "payment_source");
            if (source == nullptr || Child(*source, "card") == nullptr) continue;
            cards.push_back(ParseCard(token));
        }
        return cards;
    }

    void DisableCard(const std::string& cardId) override {
        Send("DELETE", "/v3/vault/payment-tokens/" + PercentEncode(cardId), "", "",
            Payments::RetryPolicy::Default());
    }

    Payments::RefundResult RefundPayment(
        const std::string& paymentId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& reason,
        const Payments::RetryPolicy& retryPolicy) override {
        const std::string code = Upper(currency);
        Json::JsonObject body{{"amount", Money(amountCents, code)}};
        if (!reason.empty()) {
            body["note_to_payer"] = Json::Value(Truncate(reason, kMaxNoteToPayerLength));
        }
        Json::Value refund = Post(
            "/v2/payments/captures/" + PercentEncode(paymentId) + "/refund", Json::Value(body),
            idempotencyKey, retryPolicy);

        Payments::RefundResult result;
        result.refundId = StringOf(refund, "id");
        result.status = RefundStatus(StringOf(refund, "status"));
        result.currency = code;
        result.amountCents = amountCents;
        if (const Json::Value* amount = Child(refund, "amount")) {
            if (auto cents = Payments::ParseDecimalAmount(StringOf(*amount, "value"), code)) {
                result.amountCents = *cents;
            }
            if (!StringOf(*amount, "currency_code").empty()) {
                result.currency = Upper(StringOf(*amount, "currency_code"));
            }
        }
        result.rawJson = refund.ToString();
        return result;
    }

    Payments::ConnectionResult TestConnection() override {
        Payments::ConnectionResult result;
        try {
            // A fresh token every time: a cached one would prove nothing about
            // the keys just entered.
            Json::Value token = RequestToken(Payments::RetryPolicy::NoRetry());
            result.ok = true;
            // The token names the app it belongs to.
            result.accountName = StringOf(token, "app_id");
        } catch (const Payments::ProcessorException& e) {
            result.ok = false;
            result.error = e.GetDetail();
        } catch (const Payments::NetworkException& e) {
            result.ok = false;
            result.error = std::string("Could not reach PayPal: ") + e.what();
        }
        return result;
    }

    bool VerifyWebhook(
        const WebhookHeaders& headers,
        std::string_view rawBody,
        const std::string& webhookId) override {
        if (webhookId.empty() || headers.transmissionId.empty() || headers.transmissionTime.empty() ||
            headers.transmissionSig.empty() || headers.certUrl.empty() || headers.authAlgo.empty() ||
            rawBody.empty()) {
            return false;
        }
        // PayPal's signature covers the event byte for byte, so the event goes
        // into the request as it arrived, not re-written from a parsed copy
        // (which could order its keys or write its numbers differently).
        Json::Value outer(Json::JsonObject{
            {"auth_algo", Json::Value(headers.authAlgo)},
            {"cert_url", Json::Value(headers.certUrl)},
            {"transmission_id", Json::Value(headers.transmissionId)},
            {"transmission_sig", Json::Value(headers.transmissionSig)},
            {"transmission_time", Json::Value(headers.transmissionTime)},
            {"webhook_id", Json::Value(webhookId)},
            {"webhook_event", Json::Value(std::string("@@EVENT@@"))},
        });
        std::string body = outer.ToString();
        const std::string placeholder = "\"@@EVENT@@\"";
        const size_t at = body.find(placeholder);
        if (at == std::string::npos) return false;
        body.replace(at, placeholder.size(), std::string(rawBody));

        // A POST, but it only asks: PayPal's last answer about the event counts,
        // whatever became of the tries before it.
        Json::Value answer = SendBody(
            "POST", "/v1/notifications/verify-webhook-signature", body, "",
            Payments::RetryPolicy::Default(), /*changesSomething=*/false);
        return StringOf(answer, "verification_status") == "SUCCESS";
    }

private:
    static bool IsMerchantCustomerId(const std::string& customerId) {
        return customerId.rfind(kMerchantCustomerPrefix, 0) == 0;
    }

    static Json::Value Money(int64_t cents, const std::string& currency) {
        return Json::Value(Json::JsonObject{
            {"currency_code", Json::Value(currency)},
            {"value", Json::Value(Payments::FormatDecimalAmount(cents, currency))},
        });
    }

    static Json::Value OrderBody(
        int64_t amountCents, const std::string& currency, const std::string& note,
        const Json::Value* paymentSource) {
        Json::JsonObject unit{{"amount", Money(amountCents, currency)}};
        if (!note.empty()) {
            unit["description"] = Json::Value(Truncate(note, kMaxDescriptionLength));
        }
        Json::JsonObject body{
            {"intent", Json::Value(std::string("CAPTURE"))},
            {"purchase_units", Json::Value(Json::JsonArray{Json::Value(unit)})},
        };
        if (paymentSource != nullptr) {
            body["payment_source"] = *paymentSource;
        }
        return Json::Value(body);
    }

    // The buyer confirmed `orderId` in Card Fields; charge it, but only if it
    // is the order the server meant.
    Payments::PaymentResult CaptureApprovedOrder(
        const std::string& orderId, int64_t amountCents, const std::string& currency,
        const std::string& idempotencyKey, const Payments::RetryPolicy& retryPolicy) {
        if (orderId.empty()) {
            throw Payments::InvalidRequestException(
                "invalid_source", "A card source from PayPal is an approved order id.", "source");
        }
        const std::string orderPath = "/v2/checkout/orders/" + PercentEncode(orderId);
        Json::Value order = Get(orderPath, retryPolicy);

        const Json::Value* unit = First(order, "purchase_units");
        const Json::Value* amount = unit == nullptr ? nullptr : Child(*unit, "amount");
        std::optional<int64_t> orderCents = amount == nullptr
            ? std::nullopt
            : Payments::ParseDecimalAmount(StringOf(*amount, "value"), currency);
        if (amount == nullptr || StringOf(*amount, "currency_code") != currency ||
            orderCents != amountCents) {
            throw Payments::InvalidRequestException(
                "amount_mismatch", "That order is not for the amount being charged.", "amount");
        }

        const std::string status = StringOf(order, "status");
        // An order that is COMPLETED was captured by some call. Only a retry of
        // that call, with its PayPal-Request-Id, gets the same capture back
        // from the POST below; any other call is refused (ORDER_ALREADY_CAPTURED),
        // so one order never answers for a second purchase.
        if (status == "PAYER_ACTION_REQUIRED") {
            throw Payments::PaymentDeclinedException(
                "authentication_required",
                "This card needs the customer to confirm the payment with their bank.");
        }
        if (status != "APPROVED" && status != "COMPLETED") {
            throw Payments::InvalidRequestException(
                "order_not_approved", "The card was not confirmed, so nothing was charged.", "source");
        }

        Json::Value captured = Post(
            orderPath + "/capture", Json::Value(Json::JsonObject{}), idempotencyKey, retryPolicy);
        return ResultOfOrder(captured, amountCents, currency);
    }

    // The payment an order's capture made, as ours.
    static Payments::PaymentResult ResultOfOrder(
        const Json::Value& order, int64_t amountCents, const std::string& currency) {
        const std::string orderStatus = StringOf(order, "status");
        if (orderStatus == "PAYER_ACTION_REQUIRED") {
            throw Payments::PaymentDeclinedException(
                "authentication_required",
                "This card needs the customer to confirm the payment with their bank.");
        }

        const Json::Value* unit = First(order, "purchase_units");
        const Json::Value* payments = unit == nullptr ? nullptr : Child(*unit, "payments");
        const Json::Value* capture = payments == nullptr ? nullptr : First(*payments, "captures");
        if (capture == nullptr) {
            throw Payments::PaymentDeclinedException(
                "not_captured", "PayPal did not take the payment.");
        }

        const std::string captureStatus = StringOf(*capture, "status");
        if (captureStatus == "DECLINED" || captureStatus == "FAILED") {
            std::string reason = "INSTRUMENT_DECLINED";
            if (const Json::Value* processor = Child(*capture, "processor_response")) {
                if (!StringOf(*processor, "response_code").empty()) {
                    reason = StringOf(*processor, "response_code");
                }
            }
            throw Payments::PaymentDeclinedException(
                reason, "Your card was declined.");
        }

        Payments::PaymentResult result;
        result.paymentId = StringOf(*capture, "id");
        result.status = CaptureStatus(captureStatus);
        result.amountCents = amountCents;
        result.currency = currency;
        if (const Json::Value* amount = Child(*capture, "amount")) {
            if (auto cents = Payments::ParseDecimalAmount(StringOf(*amount, "value"), currency)) {
                result.amountCents = *cents;
            }
        }
        result.rawJson = order.ToString();
        return result;
    }

    static Payments::CardInfo ParseCard(const Json::Value& token) {
        Payments::CardInfo info;
        info.cardId = StringOf(token, "id");
        const Json::Value* source = Child(token, "payment_source");
        const Json::Value* card = source == nullptr ? nullptr : Child(*source, "card");
        if (card != nullptr) {
            info.brand = CardBrand(StringOf(*card, "brand"));
            info.last4 = StringOf(*card, "last_digits");
            // "2029-04".
            const std::string expiry = StringOf(*card, "expiry");
            if (expiry.size() >= 7 && expiry[4] == '-') {
                info.expYear = std::atoll(expiry.substr(0, 4).c_str());
                info.expMonth = std::atoll(expiry.substr(5, 2).c_str());
            }
        }
        // A payment token that is listed can be charged.
        info.enabled = true;
        return info;
    }

    // ---- Requests --------------------------------------------------------

    Json::Value Get(const std::string& path, const Payments::RetryPolicy& retryPolicy) {
        return Send("GET", path, "", "", retryPolicy);
    }

    Json::Value Post(
        const std::string& path, const Json::Value& body, const std::string& idempotencyKey,
        const Payments::RetryPolicy& retryPolicy) {
        return SendBody(
            "POST", path, body.ToString(), idempotencyKey, retryPolicy, /*changesSomething=*/true);
    }

    Json::Value Send(
        const std::string& method, const std::string& path, const std::string& body,
        const std::string& idempotencyKey, const Payments::RetryPolicy& retryPolicy) {
        return SendBody(
            method, path, body, idempotencyKey, retryPolicy, /*changesSomething=*/method != "GET");
    }

    // One OAuth request for a token. Always goes to PayPal.
    Json::Value RequestToken(const Payments::RetryPolicy& retryPolicy) {
        Http::HttpRequest request;
        request.url = baseUrl_ + "/v1/oauth2/token";
        request.method = "POST";
        request.timeoutMilliseconds = kRequestTimeoutMilliseconds;
        request.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
        request.body = "grant_type=client_credentials";
        request.headers = {
            {"Authorization", "Basic " + Base64(clientId_ + ":" + clientSecret_)},
            {"Content-Type", "application/x-www-form-urlencoded"},
            {"Accept", "application/json"},
        };
        Payments::UnansweredAttempt unanswered(/*changesSomething=*/false);
        return Execute(request, retryPolicy, unanswered);
    }

    // The cached access token, or a new one when it is missing or about to run
    // out. Returns whether the token came from the cache. The lock is not held
    // while PayPal is asked: a client is shared by requests, and a slow PayPal
    // must not make them queue one behind another. Requests that find no token
    // at the same moment each ask for one, and the last answer is kept.
    std::string AccessToken(bool* wasCached) {
        const auto now = clock_();
        {
            std::lock_guard<std::mutex> lock(tokenMutex_);
            if (!token_.empty() && now < tokenExpiresAt_) {
                *wasCached = true;
                return token_;
            }
        }
        *wasCached = false;
        Json::Value answer = RequestToken(Payments::RetryPolicy::Default());
        const std::string token = StringOf(answer, "access_token");
        if (token.empty()) {
            throw Payments::AuthenticationException(
                "invalid_client", "PayPal did not give an access token.");
        }
        int64_t seconds = IntOf(answer, "expires_in");
        if (seconds <= 0) seconds = 300;
        const auto lifetime = std::chrono::seconds(seconds);
        std::lock_guard<std::mutex> lock(tokenMutex_);
        token_ = token;
        tokenExpiresAt_ = now + (lifetime > kTokenSafetyMargin ? lifetime - kTokenSafetyMargin
                                                               : std::chrono::seconds(0));
        return token;
    }

    // Drops `refused` from the cache, unless another request has already
    // replaced it with a newer token.
    void ForgetToken(const std::string& refused) {
        std::lock_guard<std::mutex> lock(tokenMutex_);
        if (token_ == refused) token_.clear();
    }

    // `changesSomething`: whether the request can change anything at PayPal, so
    // that a try nobody answered matters (Payments::UnansweredAttempt).
    Json::Value SendBody(
        const std::string& method, const std::string& path, const std::string& body,
        const std::string& idempotencyKey, const Payments::RetryPolicy& retryPolicy,
        bool changesSomething) {
        Payments::UnansweredAttempt unanswered(changesSomething);
        bool retriedWithFreshToken = false;
        while (true) {
            bool wasCached = false;
            std::string token;
            try {
                token = AccessToken(&wasCached);
            } catch (const std::exception&) {
                // No new token to try again with: an attempt sent with the old
                // one may still have gone through.
                unanswered.Throw();
            }

            Http::HttpRequest request;
            request.url = baseUrl_ + path;
            request.method = method;
            request.timeoutMilliseconds = kRequestTimeoutMilliseconds;
            request.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
            request.headers = {
                {"Authorization", "Bearer " + token},
                {"Accept", "application/json"},
                // Asks for the finished order or refund back, not just a link.
                {"Prefer", "return=representation"},
            };
            if (method == "POST") {
                request.body = body.empty() ? "{}" : body;
                request.headers["Content-Type"] = "application/json";
                if (!idempotencyKey.empty()) {
                    request.headers["PayPal-Request-Id"] = idempotencyKey;
                }
            }
            try {
                return Execute(request, retryPolicy, unanswered);
            } catch (const Payments::AuthenticationException&) {
                // A cached token PayPal no longer accepts (revoked, or the
                // clock drifted): get a new one and try once more.
                if (!wasCached || retriedWithFreshToken) unanswered.Throw();
                retriedWithFreshToken = true;
                ForgetToken(token);
            }
        }
    }

    // One request, retried on a rate limit, a PayPal 5xx, a lost connection or
    // an unreadable answer (ParseAnswer) as the policy allows. The same
    // PayPal-Request-Id goes with every attempt, so a request PayPal did receive
    // is never run twice. An attempt nobody answered is what the caller hears of,
    // unless a later one settles it. A refused token is left to SendBody, which
    // may try again with a new one.
    Json::Value Execute(
        const Http::HttpRequest& request, const Payments::RetryPolicy& retryPolicy,
        Payments::UnansweredAttempt& unanswered) {
        int attempt = 0;
        while (true) {
            try {
                Http::HttpResponse response;
                try {
                    response = http_->Execute(request);
                } catch (const std::exception& e) {
                    throw Payments::NetworkException(e.what());
                }
                Json::Value body = ParseAnswer(response, unanswered.ChangesSomething());
                if (response.statusCode >= 400) {
                    ThrowPayPalError(response.statusCode, body);
                }
                return body;
            } catch (const Payments::NetworkException&) {
                unanswered.Remember();
                if (attempt >= retryPolicy.maxRetries) throw;
            } catch (const Payments::ServerException&) {
                unanswered.Remember();
                if (attempt >= retryPolicy.maxRetries) throw;
            } catch (const Payments::RateLimitException&) {
                if (attempt >= retryPolicy.maxRetries) unanswered.Throw();
            } catch (const Payments::InvalidRequestException&) {
                unanswered.Throw();
            }
            std::this_thread::sleep_for(Payments::BackoffDelay(attempt, retryPolicy));
            ++attempt;
        }
    }

    Http::HttpClientPtr http_;
    std::string clientId_;
    std::string clientSecret_;
    std::string baseUrl_;
    Clock clock_;

    std::mutex tokenMutex_;
    std::string token_;
    std::chrono::steady_clock::time_point tokenExpiresAt_;
};

}  // namespace

std::string_view PayPalBaseUrl(Payments::Mode mode) {
    return mode == Payments::Mode::Live ? kLiveBaseUrl : kSandboxBaseUrl;
}

Payments::ProcessorClientPtr MakePayPalClient(
    Http::HttpClientPtr httpClient,
    std::string clientId,
    std::string clientSecret,
    Payments::Mode mode,
    Clock clock) {
    return std::make_shared<PayPalClientImpl>(
        std::move(httpClient), std::move(clientId), std::move(clientSecret), mode, std::move(clock));
}

PayPalExtrasPtr AsPayPalExtras(const Payments::ProcessorClientPtr& client) {
    return std::dynamic_pointer_cast<PayPalExtras>(client);
}

}  // namespace PayPal
