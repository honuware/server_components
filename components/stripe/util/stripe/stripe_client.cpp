#include "stripe_client.h"

#include <algorithm>
#include <cctype>
#include <thread>

#include "stripe_form.h"
#include "util/json_value.h"

namespace Stripe {

namespace {

constexpr std::string_view kApiVersion = "2024-06-20";
constexpr std::string_view kBaseUrl = "https://api.stripe.com/v1";

// A card payment is several round trips at most; a request that has taken
// this long has been lost, and the retry policy decides what happens next.
constexpr long kRequestTimeoutMilliseconds = 30000;
constexpr long kConnectTimeoutMilliseconds = 10000;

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

bool BoolOf(const Json::Value& json, std::string_view key) {
    const Json::Value* child = Child(json, key);
    return child != nullptr && child->Is<bool>() && child->Get<bool>();
}

// A field Stripe sends as either an id string or, when expanded, the object.
std::string IdOf(const Json::Value& json, std::string_view key) {
    const Json::Value* child = Child(json, key);
    if (child == nullptr) return {};
    if (child->HasChildren()) return StringOf(*child, "id");
    return child->ToSimpleString();
}

// What Stripe answered. An answer that isn't a JSON object reads as an empty one,
// except a success to a request that changes something: whether it was done is
// then unknown, so it counts as a try nobody answered.
Json::Value ParseAnswer(const Http::HttpResponse& response, bool changesSomething) {
    try {
        Json::Value body = Json::Value::FromText(response.body);
        if (body.HasChildren()) return body;
    } catch (const std::exception&) {
        // Not JSON: handled below, like JSON that isn't an object.
    }
    if (changesSomething && response.statusCode < 400) {
        throw Payments::ServerException("invalid_response", "Stripe's answer could not be read.");
    }
    return Json::Value(Json::JsonObject{});
}

std::string Upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// ---- Stripe's words onto ours ---------------------------------------------

std::string PaymentStatus(const std::string& stripeStatus) {
    if (stripeStatus == "succeeded") return "COMPLETED";
    if (stripeStatus == "requires_capture") return "APPROVED";
    if (stripeStatus == "processing") return "PENDING";
    if (stripeStatus == "canceled") return "CANCELED";
    return "FAILED";
}

std::string RefundStatus(const std::string& stripeStatus) {
    if (stripeStatus == "succeeded") return "COMPLETED";
    if (stripeStatus == "pending" || stripeStatus == "requires_action") return "PENDING";
    if (stripeStatus == "canceled") return "CANCELED";
    return "FAILED";
}

// Square's names for the card brands, which the app shows and stores.
std::string CardBrand(const std::string& stripeBrand) {
    if (stripeBrand == "amex") return "AMERICAN_EXPRESS";
    if (stripeBrand == "diners") return "DISCOVER_DINERS";
    if (stripeBrand == "unionpay") return "CHINA_UNIONPAY";
    return Upper(stripeBrand);
}

[[noreturn]] void ThrowStripeError(int statusCode, const Json::Value& body) {
    std::string type = "api_error";
    std::string code;
    std::string message = "Stripe returned an error.";
    std::string param;
    const Json::Value* error = Child(body, "error");
    if (error != nullptr && error->HasChildren()) {
        if (!StringOf(*error, "type").empty()) type = StringOf(*error, "type");
        code = StringOf(*error, "code");
        if (!StringOf(*error, "message").empty()) message = StringOf(*error, "message");
        param = StringOf(*error, "param");
        // A decline says why in decline_code (generic_decline, insufficient_funds).
        if (type == "card_error" && !StringOf(*error, "decline_code").empty()) {
            code = StringOf(*error, "decline_code");
        }
    }
    if (code.empty()) code = type;

    if (statusCode == 401 || statusCode == 403) {
        // 401 is a key Stripe doesn't know; 403 is a restricted key without
        // the permission. The message says which, in Stripe's words.
        throw Payments::AuthenticationException(code, message);
    }
    if (statusCode == 429 || type == "rate_limit_error") {
        throw Payments::RateLimitException(message);
    }
    if (statusCode >= 500 || type == "api_error") {
        throw Payments::ServerException(code, message);
    }
    if (type == "card_error") {
        throw Payments::PaymentDeclinedException(code, message);
    }
    throw Payments::InvalidRequestException(code, message, param);
}

// ---- The client -----------------------------------------------------------

class StripeClientImpl : public Payments::ProcessorClient {
public:
    StripeClientImpl(Http::HttpClientPtr httpClient, std::string secretKey)
        : http_(std::move(httpClient)), secretKey_(std::move(secretKey)) {}

    Payments::Processor GetProcessor() const override { return Payments::Processor::Stripe; }

    Payments::PaymentResult CreatePayment(
        const std::string& sourceId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note,
        const std::string& customerId,
        const Payments::RetryPolicy& retryPolicy,
        bool offSession) override {
        FormBody form;
        form.Add("amount", amountCents)
            .Add("currency", Lower(currency))
            .Add("payment_method", sourceId)
            .AddBool("confirm", true)
            .AddIfPresent("customer", customerId)
            .AddIfPresent("description", note)
            // Cards only: nothing here can send the customer to another page
            // to finish, so nothing may ask them to.
            .AddBool("automatic_payment_methods[enabled]", true)
            .Add("automatic_payment_methods[allow_redirects]", "never");
        if (offSession) {
            form.AddBool("off_session", true);
        }

        Json::Value intent = Post("/payment_intents", form, idempotencyKey, retryPolicy);

        const std::string status = StringOf(intent, "status");
        if (status == "requires_action" && !offSession) {
            // The customer is at the checkout and can confirm with their bank
            // (3-D Secure): hand back the PaymentIntent's client secret, which
            // the browser's Stripe.js finishes. Nothing has been paid yet.
            Payments::PaymentResult pending;
            pending.paymentId = StringOf(intent, "id");
            pending.status = "REQUIRES_ACTION";
            pending.amountCents = IntOf(intent, "amount");
            pending.currency = Upper(StringOf(intent, "currency"));
            pending.clientSecret = StringOf(intent, "client_secret");
            pending.rawJson = intent.ToString();
            return pending;
        }
        if (status == "requires_action" || status == "requires_payment_method") {
            // The customer's own authentication is needed and nobody is there
            // to give it (or the card was refused without an error).
            throw Payments::PaymentDeclinedException(
                "authentication_required",
                "This card needs the customer to confirm the payment with their bank.");
        }

        Payments::PaymentResult result;
        result.paymentId = StringOf(intent, "id");
        result.status = PaymentStatus(status);
        result.amountCents =
            IntOf(intent, "amount_received") > 0 ? IntOf(intent, "amount_received") : IntOf(intent, "amount");
        result.currency = Upper(StringOf(intent, "currency"));
        result.rawJson = intent.ToString();
        return result;
    }

    Payments::CustomerResult CreateCustomer(
        const std::string& idempotencyKey,
        const std::string& email,
        const std::string& firstName,
        const std::string& lastName) override {
        std::string name = firstName;
        if (!name.empty() && !lastName.empty()) name += " ";
        name += lastName;

        FormBody form;
        form.AddIfPresent("email", email).AddIfPresent("name", name);
        Json::Value customer =
            Post("/customers", form, idempotencyKey, Payments::RetryPolicy::Default());
        return {StringOf(customer, "id"), customer.ToString()};
    }

    Payments::CustomerResult GetCustomer(const std::string& customerId) override {
        Json::Value customer =
            Get("/customers/" + PercentEncode(customerId), Payments::RetryPolicy::Default());
        if (BoolOf(customer, "deleted")) {
            throw Payments::InvalidRequestException(
                "resource_missing", "That customer has been deleted at Stripe.", "customer");
        }
        return {StringOf(customer, "id"), customer.ToString()};
    }

    Payments::CardSetup BeginCardSave(
        const std::string& idempotencyKey, const std::string& customerId) override {
        FormBody form;
        form.Add("customer", customerId)
            // The card will be charged when the customer isn't there.
            .Add("usage", "off_session")
            .AddBool("automatic_payment_methods[enabled]", true)
            .Add("automatic_payment_methods[allow_redirects]", "never");
        Json::Value setup =
            Post("/setup_intents", form, idempotencyKey, Payments::RetryPolicy::Default());
        return {StringOf(setup, "id"), StringOf(setup, "client_secret")};
    }

    Payments::CardResult CreateCard(
        const std::string& idempotencyKey,
        const std::string& sourceId,
        const std::string& customerId) override {
        std::string paymentMethodId;
        if (sourceId.rfind("seti_", 0) == 0) {
            Json::Value setup =
                Get("/setup_intents/" + PercentEncode(sourceId), Payments::RetryPolicy::Default());
            if (StringOf(setup, "status") != "succeeded") {
                throw Payments::InvalidRequestException(
                    "setup_not_complete", "The card was not confirmed, so it was not saved.",
                    "setup_intent");
            }
            const std::string setupCustomer = IdOf(setup, "customer");
            if (!customerId.empty() && !setupCustomer.empty() && setupCustomer != customerId) {
                throw Payments::InvalidRequestException(
                    "customer_mismatch", "That card was set up for a different customer.",
                    "customer");
            }
            paymentMethodId = IdOf(setup, "payment_method");
        } else if (sourceId.rfind("pm_", 0) == 0) {
            FormBody form;
            form.Add("customer", customerId);
            Post("/payment_methods/" + PercentEncode(sourceId) + "/attach", form, idempotencyKey,
                Payments::RetryPolicy::Default());
            paymentMethodId = sourceId;
        } else {
            throw Payments::InvalidRequestException(
                "invalid_source", "A card source from Stripe starts with seti_ or pm_.", "source");
        }

        Json::Value method = Get(
            "/payment_methods/" + PercentEncode(paymentMethodId), Payments::RetryPolicy::Default());
        Payments::CardInfo info = ParseCard(method);
        return {info.cardId, info.brand, info.last4, info.expMonth, info.expYear, method.ToString()};
    }

    std::vector<Payments::CardInfo> ListCards(const std::string& customerId) override {
        Json::Value list = Get(
            "/payment_methods?type=card&limit=100&customer=" + PercentEncode(customerId),
            Payments::RetryPolicy::Default());
        std::vector<Payments::CardInfo> cards;
        const Json::Value* data = Child(list, "data");
        if (data == nullptr || !data->IsArray()) return cards;
        for (const Json::Value& method : data->GetArray()) {
            cards.push_back(ParseCard(method));
        }
        return cards;
    }

    void DisableCard(const std::string& cardId) override {
        // A detached PaymentMethod can't be charged and no longer lists.
        Post("/payment_methods/" + PercentEncode(cardId) + "/detach", FormBody(),
            /*idempotencyKey=*/"", Payments::RetryPolicy::Default());
    }

    Payments::RefundResult RefundPayment(
        const std::string& paymentId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& reason,
        const Payments::RetryPolicy& retryPolicy) override {
        FormBody form;
        // Stripe's `reason` takes only three fixed words, so ours rides along
        // as metadata, where the studio sees it on the refund in the dashboard.
        form.Add("payment_intent", paymentId)
            .Add("amount", amountCents)
            .AddIfPresent("metadata[reason]", reason);
        Json::Value refund = Post("/refunds", form, idempotencyKey, retryPolicy);

        Payments::RefundResult result;
        result.refundId = StringOf(refund, "id");
        result.status = RefundStatus(StringOf(refund, "status"));
        result.amountCents = IntOf(refund, "amount");
        result.currency = Upper(StringOf(refund, "currency").empty() ? currency
                                                                      : StringOf(refund, "currency"));
        result.rawJson = refund.ToString();
        return result;
    }

    Payments::ConnectionResult TestConnection() override {
        Payments::ConnectionResult result;
        const Payments::RetryPolicy noRetry = Payments::RetryPolicy::NoRetry();
        try {
            try {
                Json::Value account = Get("/account", noRetry);
                result.accountName = AccountName(account);
            } catch (const Payments::AuthenticationException& e) {
                // A restricted key may be allowed everything but reading the
                // account; only a key Stripe doesn't know stops here.
                if (e.GetDetail().find("permission") == std::string::npos) {
                    result.error = e.GetDetail();
                    return result;
                }
            }

            // The writes the app makes, each sent so that Stripe refuses it for
            // what is missing or doesn't exist, once it has checked the key may
            // make it: a key without the permission answers 403, one with it
            // answers 400 or 404, and nothing is created or changed. (An empty
            // POST to /customers would create a customer, so Customers and the
            // PaymentMethods writes name an id that isn't there.) A read
            // permission proves nothing here: a key may read and not write.
            struct Probe { const char* name; const char* path; };
            const Probe probes[] = {
                {"Customers", "/customers/cus_permission_check"},
                {"PaymentIntents", "/payment_intents"},
                {"SetupIntents", "/setup_intents/seti_permission_check/cancel"},
                {"PaymentMethods", "/payment_methods/pm_permission_check/detach"},
                {"Refunds", "/refunds"},
            };
            bool all = true;
            for (const Probe& probe : probes) {
                bool granted = true;
                try {
                    Post(probe.path, FormBody(), /*idempotencyKey=*/"", noRetry);
                } catch (const Payments::AuthenticationException& e) {
                    granted = false;
                    if (result.error.empty()) result.error = e.GetDetail();
                } catch (const Payments::InvalidRequestException&) {
                    // Refused for what the request lacks: the key may make it.
                }
                all = all && granted;
                result.permissions.push_back({probe.name, granted});
            }
            result.ok = all;
            if (all) result.error.clear();
        } catch (const Payments::ProcessorException& e) {
            result.ok = false;
            result.error = e.GetDetail();
        } catch (const Payments::NetworkException& e) {
            result.ok = false;
            result.error = std::string("Could not reach Stripe: ") + e.what();
        }
        return result;
    }

private:
    static Payments::CardInfo ParseCard(const Json::Value& method) {
        Payments::CardInfo info;
        info.cardId = StringOf(method, "id");
        const Json::Value* card = Child(method, "card");
        if (card != nullptr) {
            info.brand = CardBrand(StringOf(*card, "brand"));
            info.last4 = StringOf(*card, "last4");
            info.expMonth = IntOf(*card, "exp_month");
            info.expYear = IntOf(*card, "exp_year");
        }
        // A PaymentMethod that is listed is attached, so it can be charged.
        info.enabled = true;
        return info;
    }

    static std::string AccountName(const Json::Value& account) {
        const Json::Value* settings = Child(account, "settings");
        if (settings != nullptr) {
            const Json::Value* dashboard = Child(*settings, "dashboard");
            if (dashboard != nullptr && !StringOf(*dashboard, "display_name").empty()) {
                return StringOf(*dashboard, "display_name");
            }
        }
        const Json::Value* profile = Child(account, "business_profile");
        if (profile != nullptr && !StringOf(*profile, "name").empty()) {
            return StringOf(*profile, "name");
        }
        return StringOf(account, "id");
    }

    Json::Value Get(const std::string& path, const Payments::RetryPolicy& retryPolicy) {
        return Send("GET", path, FormBody(), "", retryPolicy);
    }

    Json::Value Post(
        const std::string& path, const FormBody& form, const std::string& idempotencyKey,
        const Payments::RetryPolicy& retryPolicy) {
        return Send("POST", path, form, idempotencyKey, retryPolicy);
    }

    Http::HttpRequest BuildRequest(
        const std::string& method, const std::string& path, const FormBody& form,
        const std::string& idempotencyKey) const {
        Http::HttpRequest request;
        request.url = std::string(kBaseUrl) + path;
        request.method = method;
        request.timeoutMilliseconds = kRequestTimeoutMilliseconds;
        request.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
        request.headers = {
            {"Authorization", "Bearer " + secretKey_},
            {"Stripe-Version", std::string(kApiVersion)},
            {"Accept", "application/json"},
        };
        if (method == "POST") {
            request.body = form.Encode();
            request.headers["Content-Type"] = "application/x-www-form-urlencoded";
            if (!idempotencyKey.empty()) {
                request.headers["Idempotency-Key"] = idempotencyKey;
            }
        }
        return request;
    }

    // One request, retried on a rate limit, a Stripe 5xx, a lost connection or
    // an unreadable answer (ParseAnswer) as the policy allows. The same
    // Idempotency-Key goes with every attempt, so a request Stripe did receive is
    // never run twice. An attempt nobody answered is what the caller hears of,
    // unless a later one settles it.
    Json::Value Send(
        const std::string& method, const std::string& path, const FormBody& form,
        const std::string& idempotencyKey, const Payments::RetryPolicy& retryPolicy) {
        Payments::UnansweredAttempt unanswered(/*changesSomething=*/method != "GET");
        int attempt = 0;
        while (true) {
            try {
                Http::HttpResponse response;
                try {
                    response = http_->Execute(BuildRequest(method, path, form, idempotencyKey));
                } catch (const std::exception& e) {
                    throw Payments::NetworkException(e.what());
                }
                Json::Value body = ParseAnswer(response, unanswered.ChangesSomething());
                if (response.statusCode >= 400) {
                    ThrowStripeError(response.statusCode, body);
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
            } catch (const Payments::AuthenticationException&) {
                unanswered.Throw();
            }
            std::this_thread::sleep_for(Payments::BackoffDelay(attempt, retryPolicy));
            ++attempt;
        }
    }

    Http::HttpClientPtr http_;
    std::string secretKey_;
};

}  // namespace

std::string_view StripeApiVersion() { return kApiVersion; }

Payments::ProcessorClientPtr MakeStripeClient(Http::HttpClientPtr httpClient, std::string secretKey) {
    return std::make_shared<StripeClientImpl>(std::move(httpClient), std::move(secretKey));
}

}  // namespace Stripe
