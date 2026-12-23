#include "square_client.h"
#include "square_errors.h"

#include "util/json_value.h"

#include <chrono>
#include <exception>
#include <random>
#include <thread>

namespace Square {

namespace {

constexpr std::string_view kApiVersion = "2024-01-18";
constexpr std::string_view kSandboxBaseUrl = "https://connect.squareupsandbox.com/v2";
constexpr std::string_view kProductionBaseUrl = "https://connect.squareup.com/v2";

// The same limits as the other processors' clients: a request that has taken
// this long has been lost, and the retry policy decides what happens next.
constexpr long kRequestTimeoutMilliseconds = 30000;
constexpr long kConnectTimeoutMilliseconds = 10000;

// Determine if an error is retryable based on status code
bool IsRetryableStatusCode(int statusCode) {
    // 429 (rate limit) and 5xx (server errors) are retryable
    return statusCode == 429 || (statusCode >= 500 && statusCode < 600);
}

// Calculate delay for exponential backoff with optional jitter
std::chrono::milliseconds CalculateBackoffDelay(
    int attempt,
    const RetryPolicy& policy) {

    // Calculate exponential delay
    double delayMs = static_cast<double>(policy.initialDelay.count()) *
                     std::pow(policy.backoffMultiplier, attempt);

    // Cap at max delay
    delayMs = std::min(delayMs, static_cast<double>(policy.maxDelay.count()));

    // Add jitter (0-10% of delay)
    if (policy.addJitter && delayMs > 0) {
        static thread_local std::mt19937 gen(std::random_device{}());
        std::uniform_real_distribution<> dis(0.0, 0.1);
        delayMs *= (1.0 + dis(gen));
    }

    return std::chrono::milliseconds(static_cast<int64_t>(delayMs));
}

// The first error in a Square API error response.
struct SquareError {
    std::string category = "UNKNOWN";
    std::string code = "UNKNOWN";
    std::string detail = "An unknown error occurred";
    std::string field;
};

SquareError ReadSquareError(const Json::Value& errorJson) {
    SquareError error;
    if (!errorJson.HasChildren()) return error;

    const Json::Value* errorsArray = nullptr;
    if (!errorJson.HasChild("errors", &errorsArray) || !errorsArray->IsArray()) return error;
    const auto& errors = errorsArray->GetArray();
    if (errors.empty() || !errors[0].HasChildren()) return error;

    const Json::Value* val = nullptr;
    if (errors[0].HasChild("category", &val)) error.category = val->ToSimpleString();
    if (errors[0].HasChild("code", &val)) error.code = val->ToSimpleString();
    if (errors[0].HasChild("detail", &val)) error.detail = val->ToSimpleString();
    if (errors[0].HasChild("field", &val)) error.field = val->ToSimpleString();
    return error;
}

// Throw the exception that matches a Square API error response
void ThrowSquareError(int statusCode, const Json::Value& errorJson) {
    const auto [category, code, detail, field] = ReadSquareError(errorJson);

    // Map to appropriate exception type
    if (category == "PAYMENT_METHOD_ERROR") {
        throw PaymentDeclinedException(category, code, detail);
    }
    if (category == "INVALID_REQUEST_ERROR") {
        throw InvalidRequestException(code, detail, field);
    }
    if (category == "AUTHENTICATION_ERROR") {
        throw AuthenticationException(code, detail);
    }
    if (category == "RATE_LIMIT_ERROR" || statusCode == 429) {
        throw RateLimitException(detail);
    }
    if (statusCode >= 500) {
        throw SquareServerException(code, detail);
    }

    // Default to invalid request for other 4xx errors
    throw InvalidRequestException(code, detail, field);
}

class SquareClientImpl : public SquareClient {
public:
    SquareClientImpl(Http::HttpClientPtr httpClient, std::string accessToken, bool sandbox)
        : httpClient_(std::move(httpClient))
        , accessToken_(std::move(accessToken))
        , baseUrl_(sandbox ? std::string(kSandboxBaseUrl) : std::string(kProductionBaseUrl)) {}

    PaymentResult CreatePayment(
        const std::string& sourceId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note,
        const std::string& customerId,
        const RetryPolicy& retryPolicy) override {

        Json::JsonObject amountMoney;
        amountMoney["amount"] = amountCents;
        amountMoney["currency"] = currency;

        Json::JsonObject body;
        body["source_id"] = sourceId;
        body["idempotency_key"] = idempotencyKey;
        body["amount_money"] = Json::Value(std::move(amountMoney));

        if (!note.empty()) {
            body["note"] = note;
        }
        if (!customerId.empty()) {
            body["customer_id"] = customerId;
        }

        Json::Value bodyJson(std::move(body));

        return ExecuteWithRetry(
            "/payments",
            bodyJson.ToString(),
            retryPolicy,
            [](const Json::Value& response) {
                PaymentResult result;

                const Json::Value* payment = nullptr;
                if (!response.HasChild("payment", &payment)) {
                    throw SquareServerException("INVALID_RESPONSE",
                        "Missing 'payment' in response");
                }

                const Json::Value* val = nullptr;
                if (payment->HasChild("id", &val)) {
                    result.paymentId = val->ToSimpleString();
                }
                if (payment->HasChild("status", &val)) {
                    result.status = val->ToSimpleString();
                }

                const Json::Value* amountMoney = nullptr;
                if (payment->HasChild("amount_money", &amountMoney)) {
                    if (amountMoney->HasChild("amount", &val)) {
                        result.amountCents = val->Get<int64_t>();
                    }
                    if (amountMoney->HasChild("currency", &val)) {
                        result.currency = val->ToSimpleString();
                    }
                }

                result.rawJson = response.ToString();
                return result;
            });
    }

    CustomerResult CreateCustomer(
        const std::string& idempotencyKey,
        const std::string& email,
        const std::string& firstName,
        const std::string& lastName) override {

        Json::JsonObject body;
        body["idempotency_key"] = idempotencyKey;
        body["email_address"] = email;
        body["given_name"] = firstName;
        body["family_name"] = lastName;

        Json::Value bodyJson(std::move(body));

        return ExecuteWithRetry(
            "/customers",
            bodyJson.ToString(),
            RetryPolicy::Default(),
            [](const Json::Value& response) {
                CustomerResult result;

                const Json::Value* customer = nullptr;
                if (!response.HasChild("customer", &customer)) {
                    throw SquareServerException("INVALID_RESPONSE",
                        "Missing 'customer' in response");
                }

                const Json::Value* val = nullptr;
                if (customer->HasChild("id", &val)) {
                    result.customerId = val->ToSimpleString();
                }

                result.rawJson = response.ToString();
                return result;
            });
    }

    CustomerResult GetCustomer(const std::string& customerId) override {
        return ExecuteGetWithRetry(
            "/customers/" + customerId,
            RetryPolicy::Default(),
            [](const Json::Value& response) {
                CustomerResult result;

                const Json::Value* customer = nullptr;
                if (!response.HasChild("customer", &customer)) {
                    throw SquareServerException("INVALID_RESPONSE",
                        "Missing 'customer' in response");
                }

                const Json::Value* val = nullptr;
                if (customer->HasChild("id", &val)) {
                    result.customerId = val->ToSimpleString();
                }

                result.rawJson = response.ToString();
                return result;
            });
    }

    CreateCardResult CreateCard(
        const std::string& idempotencyKey,
        const std::string& sourceId,
        const std::string& customerId) override {

        Json::JsonObject card;
        card["customer_id"] = customerId;

        Json::JsonObject body;
        body["idempotency_key"] = idempotencyKey;
        body["source_id"] = sourceId;
        body["card"] = Json::Value(std::move(card));

        Json::Value bodyJson(std::move(body));

        return ExecuteWithRetry(
            "/cards",
            bodyJson.ToString(),
            RetryPolicy::Default(),
            [](const Json::Value& response) {
                return ParseCardResult(response);
            });
    }

    std::vector<CardInfo> ListCards(const std::string& customerId) override {
        return ExecuteGetWithRetry(
            "/cards?customer_id=" + customerId,
            RetryPolicy::Default(),
            [](const Json::Value& response) {
                std::vector<CardInfo> cards;

                const Json::Value* cardsArray = nullptr;
                if (!response.HasChild("cards", &cardsArray) || !cardsArray->IsArray()) {
                    return cards;
                }

                for (const auto& cardJson : cardsArray->GetArray()) {
                    CardInfo card;
                    const Json::Value* val = nullptr;
                    if (cardJson.HasChild("id", &val)) {
                        card.cardId = val->ToSimpleString();
                    }
                    if (cardJson.HasChild("card_brand", &val)) {
                        card.brand = val->ToSimpleString();
                    }
                    if (cardJson.HasChild("last_4", &val)) {
                        card.last4 = val->ToSimpleString();
                    }
                    if (cardJson.HasChild("exp_month", &val)) {
                        card.expMonth = val->Get<int64_t>();
                    }
                    if (cardJson.HasChild("exp_year", &val)) {
                        card.expYear = val->Get<int64_t>();
                    }
                    if (cardJson.HasChild("enabled", &val)) {
                        card.enabled = val->Get<bool>();
                    }
                    cards.push_back(std::move(card));
                }

                return cards;
            });
    }

    void DisableCard(const std::string& cardId) override {
        ExecuteWithRetry(
            "/cards/" + cardId + "/disable",
            "{}",
            RetryPolicy::Default(),
            [](const Json::Value&) {
                return 0;
            });
    }

    RefundResult RefundPayment(
        const std::string& paymentId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& reason,
        const RetryPolicy& retryPolicy) override {

        Json::JsonObject amountMoney;
        amountMoney["amount"] = amountCents;
        amountMoney["currency"] = currency;

        Json::JsonObject body;
        body["payment_id"] = paymentId;
        body["idempotency_key"] = idempotencyKey;
        body["amount_money"] = Json::Value(std::move(amountMoney));

        if (!reason.empty()) {
            body["reason"] = reason;
        }

        Json::Value bodyJson(std::move(body));

        return ExecuteWithRetry(
            "/refunds",
            bodyJson.ToString(),
            retryPolicy,
            [](const Json::Value& response) {
                RefundResult result;

                const Json::Value* refund = nullptr;
                if (!response.HasChild("refund", &refund)) {
                    throw SquareServerException("INVALID_RESPONSE",
                        "Missing 'refund' in response");
                }

                const Json::Value* val = nullptr;
                if (refund->HasChild("id", &val)) {
                    result.refundId = val->ToSimpleString();
                }
                if (refund->HasChild("status", &val)) {
                    result.status = val->ToSimpleString();
                }

                const Json::Value* amountMoney = nullptr;
                if (refund->HasChild("amount_money", &amountMoney)) {
                    if (amountMoney->HasChild("amount", &val)) {
                        result.amountCents = val->Get<int64_t>();
                    }
                    if (amountMoney->HasChild("currency", &val)) {
                        result.currency = val->ToSimpleString();
                    }
                }

                result.rawJson = response.ToString();
                return result;
            });
    }

    std::vector<LocationInfo> ListLocations() override {
        return ExecuteGetWithRetry(
            "/locations",
            RetryPolicy::Default(),
            [](const Json::Value& response) {
                std::vector<LocationInfo> locations;
                const Json::Value* locationsArray = nullptr;
                if (!response.HasChild("locations", &locationsArray) ||
                    !locationsArray->IsArray()) {
                    return locations;
                }
                for (const auto& locationJson : locationsArray->GetArray()) {
                    LocationInfo location;
                    const Json::Value* val = nullptr;
                    if (locationJson.HasChild("id", &val)) {
                        location.locationId = val->ToSimpleString();
                    }
                    if (locationJson.HasChild("name", &val)) {
                        location.name = val->ToSimpleString();
                    }
                    if (locationJson.HasChild("status", &val)) {
                        location.status = val->ToSimpleString();
                    }
                    locations.push_back(std::move(location));
                }
                return locations;
            });
    }

private:
    Http::HttpClientPtr httpClient_;
    std::string accessToken_;
    std::string baseUrl_;

    static CreateCardResult ParseCardResult(const Json::Value& response) {
        CreateCardResult result;

        const Json::Value* card = nullptr;
        if (!response.HasChild("card", &card)) {
            throw SquareServerException("INVALID_RESPONSE",
                "Missing 'card' in response");
        }

        const Json::Value* val = nullptr;
        if (card->HasChild("id", &val)) {
            result.cardId = val->ToSimpleString();
        }
        if (card->HasChild("card_brand", &val)) {
            result.brand = val->ToSimpleString();
        }
        if (card->HasChild("last_4", &val)) {
            result.last4 = val->ToSimpleString();
        }
        if (card->HasChild("exp_month", &val)) {
            result.expMonth = val->Get<int64_t>();
        }
        if (card->HasChild("exp_year", &val)) {
            result.expYear = val->Get<int64_t>();
        }

        result.rawJson = response.ToString();
        return result;
    }

    template<typename ResultParser>
    auto ExecuteGetWithRetry(
        const std::string& endpoint,
        const RetryPolicy& retryPolicy,
        ResultParser parseResult) -> decltype(parseResult(std::declval<Json::Value>())) {

        int attempt = 0;

        while (true) {
            try {
                Http::HttpRequest request;
                request.url = baseUrl_ + endpoint;
                request.method = "GET";
                request.timeoutMilliseconds = kRequestTimeoutMilliseconds;
                request.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
                request.headers = {
                    {"Authorization", "Bearer " + accessToken_},
                    {"Accept", "application/json"},
                    {"Square-Version", std::string(kApiVersion)}
                };

                Http::HttpResponse response;
                try {
                    response = httpClient_->Execute(request);
                } catch (const std::exception& e) {
                    throw NetworkException(e.what());
                }
                auto json = Json::Value::FromText(response.body);

                if (response.statusCode >= 400) {
                    if (IsRetryableStatusCode(response.statusCode) &&
                        attempt < retryPolicy.maxRetries) {
                        auto delay = CalculateBackoffDelay(attempt, retryPolicy);
                        std::this_thread::sleep_for(delay);
                        attempt++;
                        continue;
                    }
                    ThrowSquareError(response.statusCode, json);
                }

                return parseResult(json);

            } catch (const NetworkException&) {
                if (attempt < retryPolicy.maxRetries) {
                    auto delay = CalculateBackoffDelay(attempt, retryPolicy);
                    std::this_thread::sleep_for(delay);
                    attempt++;
                    continue;
                }
                throw;
            } catch (const RateLimitException&) {
                if (attempt < retryPolicy.maxRetries) {
                    auto delay = CalculateBackoffDelay(attempt, retryPolicy);
                    std::this_thread::sleep_for(delay);
                    attempt++;
                    continue;
                }
                throw;
            } catch (const SquareServerException&) {
                if (attempt < retryPolicy.maxRetries) {
                    auto delay = CalculateBackoffDelay(attempt, retryPolicy);
                    std::this_thread::sleep_for(delay);
                    attempt++;
                    continue;
                }
                throw;
            }
        }
    }

    // Reads the answer to a POST. An error page that isn't JSON (a gateway's own
    // 502) is judged by its status alone; a success that can't be read is no
    // answer, as the request may well have gone through.
    static Json::Value ParsePostResponse(const Http::HttpResponse& response) {
        try {
            return Json::Value::FromText(response.body);
        } catch (const std::exception&) {
            if (response.statusCode >= 400) return Json::Value(Json::JsonObject{});
            throw SquareServerException("INVALID_RESPONSE", "Square's answer could not be read");
        }
    }

    // One POST, retried on a rate limit, a Square 5xx or a lost connection as the
    // policy allows. Every attempt sends the same body, idempotency key included,
    // so a request Square did receive is never run twice.
    //
    // An attempt nobody answered (a lost connection, a 5xx) may have gone
    // through. Only a success or a decline on a later attempt settles that: any
    // other refusal (too many calls, say) is about the later attempt alone, so
    // the caller gets the unanswered attempt's exception, not the refusal's.
    template<typename ResultParser>
    auto ExecuteWithRetry(
        const std::string& endpoint,
        const std::string& body,
        const RetryPolicy& retryPolicy,
        ResultParser parseResult) -> decltype(parseResult(std::declval<Json::Value>())) {

        int attempt = 0;
        std::exception_ptr unanswered;  // the last attempt nobody answered

        while (true) {
            try {
                Http::HttpRequest request;
                request.url = baseUrl_ + endpoint;
                request.method = "POST";
                request.body = body;
                request.timeoutMilliseconds = kRequestTimeoutMilliseconds;
                request.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
                request.headers = {
                    {"Authorization", "Bearer " + accessToken_},
                    {"Content-Type", "application/json"},
                    {"Square-Version", std::string(kApiVersion)}
                };

                Http::HttpResponse response;
                try {
                    response = httpClient_->Execute(request);
                } catch (const std::exception& e) {
                    throw NetworkException(e.what());
                }
                Json::Value json = ParsePostResponse(response);

                if (response.statusCode < 400) {
                    return parseResult(json);
                }
                if (!IsRetryableStatusCode(response.statusCode) ||
                    attempt >= retryPolicy.maxRetries) {
                    ThrowSquareError(response.statusCode, json);
                }
                if (response.statusCode >= 500) {
                    const SquareError error = ReadSquareError(json);
                    unanswered = std::make_exception_ptr(
                        SquareServerException(error.code, error.detail));
                }
            } catch (const NetworkException&) {
                unanswered = std::current_exception();
                if (attempt >= retryPolicy.maxRetries) throw;
            } catch (const SquareServerException&) {
                unanswered = std::current_exception();
                if (attempt >= retryPolicy.maxRetries) throw;
            } catch (const PaymentDeclinedException&) {
                throw;
            } catch (const RateLimitException&) {
                if (attempt >= retryPolicy.maxRetries) {
                    if (unanswered) std::rethrow_exception(unanswered);
                    throw;
                }
            } catch (const SquareException&) {
                // Our request or our keys were refused: not worth another try.
                if (unanswered) std::rethrow_exception(unanswered);
                throw;
            }

            std::this_thread::sleep_for(CalculateBackoffDelay(attempt, retryPolicy));
            attempt++;
        }
    }
};

}  // namespace

SquareClientPtr MakeSquareClient(
    Http::HttpClientPtr httpClient,
    std::string accessToken,
    bool sandbox) {
    return std::make_shared<SquareClientImpl>(
        std::move(httpClient), std::move(accessToken), sandbox);
}

}  // namespace Square
