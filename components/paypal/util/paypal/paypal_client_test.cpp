#include "paypal_client.h"

#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "util/http/http_client_test_util.h"
#include "util/json_value.h"
#include "util/payments/processor_client_test_util.h"

namespace PayPal {
namespace {

using Payments::RetryPolicy;

constexpr const char* kTokenBody =
    R"({"access_token": "A21-TOKEN", "token_type": "Bearer", "app_id": "APP-80W284485P519543T", "expires_in": 32400})";

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

RetryPolicy FastRetries(int maxRetries) {
    RetryPolicy policy;
    policy.maxRetries = maxRetries;
    policy.initialDelay = std::chrono::milliseconds(1);
    policy.maxDelay = std::chrono::milliseconds(2);
    policy.addJitter = false;
    return policy;
}

// A PayPal that answers token requests itself and takes everything else from a
// queue, so a test lists only the answers it cares about. `now` is a clock the
// test moves.
struct Fixture {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    std::deque<Http::HttpResponse> answers;
    std::vector<Http::HttpRequest> apiRequests;
    int tokenRequests = 0;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    Payments::ProcessorClientPtr client;
    PayPalExtrasPtr extras;

    explicit Fixture(Payments::Mode mode = Payments::Mode::Test) {
        http->SetResponseHandler([this](const Http::HttpRequest& request) {
            if (Contains(request.url, "/v1/oauth2/token")) {
                ++tokenRequests;
                Http::HttpResponse response;
                response.statusCode = tokenStatus;
                response.body = tokenStatus == 200 ? kTokenBody
                    : R"({"error": "invalid_client", "error_description": "Client Authentication failed"})";
                lastTokenRequest = request;
                return response;
            }
            apiRequests.push_back(request);
            if (answers.empty()) throw std::runtime_error("no answer queued for " + request.url);
            Http::HttpResponse response = answers.front();
            answers.pop_front();
            if (response.statusCode == -1) throw std::runtime_error("connection reset");
            return response;
        });
        client = MakePayPalClient(http, "CLIENTID", "CLIENTSECRET", mode, [this] { return now; });
        extras = AsPayPalExtras(client);
    }

    void Answer(int status, const std::string& body) {
        Http::HttpResponse response;
        response.statusCode = status;
        response.body = body;
        answers.push_back(response);
    }
    void AnswerConnectionLost() {
        Http::HttpResponse response;
        response.statusCode = -1;
        answers.push_back(response);
    }

    int tokenStatus = 200;
    Http::HttpRequest lastTokenRequest;
};

Json::Value Body(const Http::HttpRequest& request) {
    return Json::Value::FromText(request.body);
}

constexpr const char* kApprovedOrder = R"({
    "id": "ORDER17CHARS000001", "status": "APPROVED",
    "purchase_units": [{"amount": {"currency_code": "USD", "value": "25.00"}}]
})";

constexpr const char* kCapturedOrder = R"({
    "id": "ORDER17CHARS000001", "status": "COMPLETED",
    "purchase_units": [{"amount": {"currency_code": "USD", "value": "25.00"},
        "payments": {"captures": [
            {"id": "CAPTURE9", "status": "COMPLETED", "amount": {"currency_code": "USD", "value": "25.00"}}
        ]}}]
})";

constexpr const char* kDeclinedBody = R"({
    "name": "UNPROCESSABLE_ENTITY", "message": "The requested action could not be performed.",
    "details": [{"issue": "INSTRUMENT_DECLINED", "description": "The instrument presented was either declined by the processor or bank."}]
})";

// ---- Access token ---------------------------------------------------------

TEST(PayPalClientTest, IsThePayPalProcessor) {
    Fixture f;
    EXPECT_EQ(f.client->GetProcessor(), Payments::Processor::PayPal);
    EXPECT_NE(f.extras, nullptr);
}

TEST(PayPalClientTest, TheTokenComesFromTheClientIdAndSecretAsBasicAuth) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(2500, "USD", "idem-0", "");

    EXPECT_EQ(f.tokenRequests, 1);
    EXPECT_EQ(f.lastTokenRequest.url, "https://api-m.sandbox.paypal.com/v1/oauth2/token");
    EXPECT_EQ(f.lastTokenRequest.method, "POST");
    EXPECT_EQ(f.lastTokenRequest.body, "grant_type=client_credentials");
    // base64("CLIENTID:CLIENTSECRET")
    EXPECT_EQ(f.lastTokenRequest.headers.at("Authorization"), "Basic Q0xJRU5USUQ6Q0xJRU5UU0VDUkVU");
    EXPECT_EQ(f.lastTokenRequest.headers.at("Content-Type"), "application/x-www-form-urlencoded");
    EXPECT_EQ(f.apiRequests[0].headers.at("Authorization"), "Bearer A21-TOKEN");
}

TEST(PayPalClientTest, TheTokenIsKeptUntilItRunsOut) {
    Fixture f;
    for (int i = 0; i < 3; ++i) f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(100, "USD", "a", "");
    f.extras->CreateOrder(100, "USD", "b", "");
    EXPECT_EQ(f.tokenRequests, 1);

    // Just inside its life (32400 s, less a minute's margin): still the same token.
    f.now += std::chrono::seconds(32400 - 61);
    f.extras->CreateOrder(100, "USD", "c", "");
    EXPECT_EQ(f.tokenRequests, 1);

    // Into the margin: a new one.
    f.now += std::chrono::seconds(2);
    f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(100, "USD", "d", "");
    EXPECT_EQ(f.tokenRequests, 2);
}

TEST(PayPalClientTest, ATokenPayPalRefusesIsReplacedOnceAndTheCallTriedAgain) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(100, "USD", "a", "");
    ASSERT_EQ(f.tokenRequests, 1);

    f.Answer(401, R"({"name": "AUTHENTICATION_FAILURE", "message": "Authentication failed due to invalid authentication credentials."})");
    f.Answer(200, kApprovedOrder);
    PayPalExtras::OrderResult order = f.extras->CreateOrder(100, "USD", "b", "");
    EXPECT_EQ(order.orderId, "ORDER17CHARS000001");
    EXPECT_EQ(f.tokenRequests, 2);
}

TEST(PayPalClientTest, ARefusedTokenDoesNotDropTheNewerOneAnotherRequestGot) {
    // Two requests share the client and both carry T1. While PayPal is refusing
    // the first, the second (sent from inside the first's answer) is refused
    // too, gets T2 and finishes. The first must then use T2, not buy a T3.
    auto http = Http::Test::MakeTestHttpClient();
    int tokens = 0;
    bool refuseFirstToken = false;
    bool interleaved = false;
    PayPalExtrasPtr extras;
    http->SetResponseHandler([&](const Http::HttpRequest& request) {
        Http::HttpResponse response;
        response.statusCode = 200;
        if (Contains(request.url, "/v1/oauth2/token")) {
            response.body = R"({"access_token": "T)" + std::to_string(++tokens) + R"(", "expires_in": 32400})";
            return response;
        }
        if (refuseFirstToken && request.headers.at("Authorization") == "Bearer T1") {
            if (!interleaved) {
                interleaved = true;
                extras->CreateOrder(100, "USD", "second", "");
            }
            response.statusCode = 401;
            response.body = R"({"name": "AUTHENTICATION_FAILURE", "message": "Authentication failed."})";
            return response;
        }
        response.body = kApprovedOrder;
        return response;
    });
    extras = AsPayPalExtras(MakePayPalClient(http, "CLIENTID", "CLIENTSECRET", Payments::Mode::Test));

    // Puts T1 in the cache; from then on PayPal refuses it.
    extras->CreateOrder(100, "USD", "earlier", "");
    ASSERT_EQ(tokens, 1);
    refuseFirstToken = true;
    extras->CreateOrder(100, "USD", "first", "");
    EXPECT_TRUE(interleaved);
    EXPECT_EQ(tokens, 2);
}

// Answers a token request only once two of them are waiting (or after five
// seconds, when they are being let through one at a time).
class TwoAtOnceHttpClient : public Http::HttpClient {
public:
    Http::HttpResponse Execute(const Http::HttpRequest& request) override {
        Http::HttpResponse response;
        response.statusCode = 200;
        if (Contains(request.url, "/v1/oauth2/token")) {
            std::unique_lock<std::mutex> lock(mutex_);
            ++waiting_;
            arrived_.notify_all();
            if (arrived_.wait_for(lock, std::chrono::seconds(5), [this] { return waiting_ >= 2; })) {
                sawTwoAtOnce = true;
            }
            response.body = kTokenBody;
        } else {
            response.body = kApprovedOrder;
        }
        return response;
    }
    std::atomic<bool> sawTwoAtOnce{false};

private:
    std::mutex mutex_;
    std::condition_variable arrived_;
    int waiting_ = 0;
};

TEST(PayPalClientTest, ASlowTokenRequestDoesNotHoldUpAnotherRequest) {
    auto http = std::make_shared<TwoAtOnceHttpClient>();
    PayPalExtrasPtr extras =
        AsPayPalExtras(MakePayPalClient(http, "CLIENTID", "CLIENTSECRET", Payments::Mode::Test));
    std::atomic<int> finished{0};
    auto order = [&](const char* key) {
        try {
            extras->CreateOrder(100, "USD", key, "");
            ++finished;
        } catch (const std::exception&) {
            // Counted by its absence.
        }
    };
    std::thread first(order, "a");
    std::thread second(order, "b");
    first.join();
    second.join();
    EXPECT_EQ(finished, 2);
    EXPECT_TRUE(http->sawTwoAtOnce);
}

TEST(PayPalClientTest, ANewTokenPayPalRefusesIsNotRetriedForever) {
    Fixture f;
    f.Answer(401, R"({"name": "AUTHENTICATION_FAILURE", "message": "Authentication failed."})");
    EXPECT_THROW(f.extras->CreateOrder(100, "USD", "a", ""), Payments::AuthenticationException);
    EXPECT_EQ(f.tokenRequests, 1);
    EXPECT_EQ(f.apiRequests.size(), 1u);
}

TEST(PayPalClientTest, WrongKeysAreAnAuthenticationException) {
    Fixture f;
    f.tokenStatus = 401;
    try {
        f.extras->CreateOrder(100, "USD", "a", "");
        FAIL() << "expected an authentication failure";
    } catch (const Payments::AuthenticationException& e) {
        EXPECT_EQ(e.GetCode(), "invalid_client");
        EXPECT_EQ(e.GetDetail(), "Client Authentication failed");
    }
}

TEST(PayPalClientTest, LiveKeysTalkToTheLiveHost) {
    Fixture f(Payments::Mode::Live);
    f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(100, "USD", "a", "");
    EXPECT_EQ(f.lastTokenRequest.url, "https://api-m.paypal.com/v1/oauth2/token");
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.paypal.com/v2/checkout/orders");
    EXPECT_EQ(PayPalBaseUrl(Payments::Mode::Test), "https://api-m.sandbox.paypal.com");
}

// ---- Orders and checkout --------------------------------------------------

TEST(PayPalClientTest, CreateOrderAsksToCaptureTheAmountInDecimal) {
    Fixture f;
    f.Answer(201, R"({"id": "ORDER1", "status": "CREATED"})");
    PayPalExtras::OrderResult order = f.extras->CreateOrder(2599, "usd", "idem-1", "Drop-in class");

    EXPECT_EQ(order.orderId, "ORDER1");
    EXPECT_EQ(order.status, "CREATED");
    const Http::HttpRequest& request = f.apiRequests[0];
    EXPECT_EQ(request.url, "https://api-m.sandbox.paypal.com/v2/checkout/orders");
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.headers.at("Content-Type"), "application/json");
    EXPECT_EQ(request.headers.at("PayPal-Request-Id"), "idem-1");
    EXPECT_GT(request.timeoutMilliseconds, 0);
    EXPECT_GT(request.connectTimeoutMilliseconds, 0);
    Json::Value body = Body(request);
    EXPECT_EQ(body["intent"].Get<std::string>(), "CAPTURE");
    const Json::Value& unit = body["purchase_units"].GetArray()[0];
    EXPECT_EQ(unit["amount"]["currency_code"].Get<std::string>(), "USD");
    EXPECT_EQ(unit["amount"]["value"].Get<std::string>(), "25.99");
    EXPECT_EQ(unit["description"].Get<std::string>(), "Drop-in class");
}

TEST(PayPalClientTest, ACheckoutCapturesTheApprovedOrderAndAnswersTheCaptureId) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.Answer(201, kCapturedOrder);

    Payments::PaymentResult result =
        f.client->CreatePayment("ORDER17CHARS000001", 2500, "USD", "idem-2", "", "", RetryPolicy::NoRetry(), false);

    EXPECT_EQ(result.paymentId, "CAPTURE9");
    EXPECT_EQ(result.status, "COMPLETED");
    EXPECT_EQ(result.amountCents, 2500);
    EXPECT_EQ(result.currency, "USD");
    ASSERT_EQ(f.apiRequests.size(), 2u);
    EXPECT_EQ(f.apiRequests[0].method, "GET");
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v2/checkout/orders/ORDER17CHARS000001");
    EXPECT_EQ(f.apiRequests[1].method, "POST");
    EXPECT_EQ(f.apiRequests[1].url, "https://api-m.sandbox.paypal.com/v2/checkout/orders/ORDER17CHARS000001/capture");
    EXPECT_EQ(f.apiRequests[1].headers.at("PayPal-Request-Id"), "idem-2");
}

TEST(PayPalClientTest, AnOrderForAnotherAmountIsRefusedAndNothingIsCaptured) {
    Fixture f;
    // The browser made an order for 1.00 and presented it for a 25.00 charge.
    f.Answer(200, R"({"id": "ORDER1", "status": "APPROVED",
        "purchase_units": [{"amount": {"currency_code": "USD", "value": "1.00"}}]})");
    try {
        f.client->CreatePayment("ORDER1", 2500, "USD", "idem-3", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected the order to be refused";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "amount_mismatch");
    }
    EXPECT_EQ(f.apiRequests.size(), 1u);
}

TEST(PayPalClientTest, AnOrderInAnotherCurrencyIsRefused) {
    Fixture f;
    f.Answer(200, R"({"id": "ORDER1", "status": "APPROVED",
        "purchase_units": [{"amount": {"currency_code": "EUR", "value": "25.00"}}]})");
    EXPECT_THROW(
        f.client->CreatePayment("ORDER1", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::InvalidRequestException);
    EXPECT_EQ(f.apiRequests.size(), 1u);
}

TEST(PayPalClientTest, AnOrderTheCardWasNeverConfirmedForIsRefused) {
    Fixture f;
    f.Answer(200, R"({"id": "ORDER1", "status": "CREATED",
        "purchase_units": [{"amount": {"currency_code": "USD", "value": "25.00"}}]})");
    try {
        f.client->CreatePayment("ORDER1", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "order_not_approved");
    }
    EXPECT_EQ(f.apiRequests.size(), 1u);
}

TEST(PayPalClientTest, ARetryOfACapturedOrderGetsTheSameCaptureBack) {
    Fixture f;
    f.Answer(200, kCapturedOrder);
    // PayPal answers a repeated PayPal-Request-Id with the response it kept.
    f.Answer(201, kCapturedOrder);
    Payments::PaymentResult result =
        f.client->CreatePayment("ORDER17CHARS000001", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
    EXPECT_EQ(result.paymentId, "CAPTURE9");
    ASSERT_EQ(f.apiRequests.size(), 2u);
    EXPECT_EQ(f.apiRequests[1].method, "POST");
    EXPECT_EQ(f.apiRequests[1].headers.at("PayPal-Request-Id"), "k");
}

TEST(PayPalClientTest, AnOrderAlreadyCapturedIsNotAnotherPurchasesPayment) {
    Fixture f;
    f.Answer(200, kCapturedOrder);
    // A different PayPal-Request-Id: PayPal refuses a second capture.
    f.Answer(422, R"({"name": "UNPROCESSABLE_ENTITY", "message": "The requested action could not be performed.",
        "details": [{"issue": "ORDER_ALREADY_CAPTURED", "description": "Order already captured."}]})");
    try {
        f.client->CreatePayment("ORDER17CHARS000001", 2500, "USD", "other-key", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "a second purchase must not be answered with the first one's capture";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "ORDER_ALREADY_CAPTURED");
    }
    ASSERT_EQ(f.apiRequests.size(), 2u);
    EXPECT_EQ(f.apiRequests[1].headers.at("PayPal-Request-Id"), "other-key");
}

TEST(PayPalClientTest, ADeclinedCaptureIsAPaymentDeclinedException) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.Answer(422, kDeclinedBody);
    try {
        f.client->CreatePayment("ORDER17CHARS000001", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "INSTRUMENT_DECLINED");
        EXPECT_TRUE(Contains(e.GetDetail(), "declined"));
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Declined);
    }
    // A decline is final: it is not retried.
    EXPECT_EQ(f.apiRequests.size(), 2u);
}

TEST(PayPalClientTest, ACaptureMarkedDeclinedIsADeclineToo) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.Answer(201, R"({"id": "ORDER17CHARS000001", "status": "COMPLETED",
        "purchase_units": [{"payments": {"captures": [{"id": "CAP1", "status": "DECLINED"}]}}]})");
    EXPECT_THROW(
        f.client->CreatePayment("ORDER17CHARS000001", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::PaymentDeclinedException);
}

TEST(PayPalClientTest, APendingCaptureIsPending) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.Answer(201, R"({"id": "ORDER17CHARS000001", "status": "COMPLETED",
        "purchase_units": [{"payments": {"captures": [
            {"id": "CAP2", "status": "PENDING", "amount": {"currency_code": "USD", "value": "25.00"}}]}}]})");
    Payments::PaymentResult result =
        f.client->CreatePayment("ORDER17CHARS000001", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
    EXPECT_EQ(result.status, "PENDING");
}

TEST(PayPalClientTest, AnOrderThatNeedsTheBuyerToAuthenticateIsADecline) {
    Fixture f;
    f.Answer(200, R"({"id": "ORDER1", "status": "PAYER_ACTION_REQUIRED",
        "purchase_units": [{"amount": {"currency_code": "USD", "value": "25.00"}}]})");
    try {
        f.client->CreatePayment("ORDER1", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "authentication_required");
    }
}

TEST(PayPalClientTest, ASourceThatIsEmptyIsRefusedBeforeAnythingIsSent) {
    Fixture f;
    EXPECT_THROW(
        f.client->CreatePayment("", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::InvalidRequestException);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(PayPalClientTest, AnOrderIdIsEncodedIntoThePath) {
    Fixture f;
    f.Answer(404, R"({"name": "RESOURCE_NOT_FOUND", "message": "The specified resource does not exist."})");
    EXPECT_THROW(
        f.client->CreatePayment("../v3/vault", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::InvalidRequestException);
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v2/checkout/orders/..%2Fv3%2Fvault");
}

// ---- A saved card is charged -----------------------------------------------

TEST(PayPalClientTest, ARenewalChargesTheVaultedCardAsMerchantInitiatedRecurring) {
    Fixture f;
    f.Answer(201, kCapturedOrder);
    Payments::PaymentResult result = f.client->CreatePayment(
        "PAYTOKEN1", 2500, "USD", "idem-4", "Monthly", "CUSTID9", RetryPolicy::NoRetry(), true);

    EXPECT_EQ(result.paymentId, "CAPTURE9");
    EXPECT_EQ(result.status, "COMPLETED");
    ASSERT_EQ(f.apiRequests.size(), 1u);
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v2/checkout/orders");
    EXPECT_EQ(f.apiRequests[0].headers.at("PayPal-Request-Id"), "idem-4");
    Json::Value body = Body(f.apiRequests[0]);
    const Json::Value& card = body["payment_source"]["card"];
    EXPECT_EQ(card["vault_id"].Get<std::string>(), "PAYTOKEN1");
    EXPECT_EQ(card["stored_credential"]["payment_initiator"].Get<std::string>(), "MERCHANT");
    EXPECT_EQ(card["stored_credential"]["payment_type"].Get<std::string>(), "RECURRING");
    EXPECT_EQ(card["stored_credential"]["usage"].Get<std::string>(), "SUBSEQUENT");
    EXPECT_EQ(body["purchase_units"].GetArray()[0]["amount"]["value"].Get<std::string>(), "25.00");
}

TEST(PayPalClientTest, ASavedCardAtCheckoutIsCustomerInitiated) {
    Fixture f;
    f.Answer(201, kCapturedOrder);
    f.client->CreatePayment("PAYTOKEN1", 2500, "USD", "idem-5", "", "CUSTID9", RetryPolicy::NoRetry(), false);
    Json::Value body = Body(f.apiRequests[0]);
    const Json::Value& stored = body["payment_source"]["card"]["stored_credential"];
    EXPECT_EQ(stored["payment_initiator"].Get<std::string>(), "CUSTOMER");
    EXPECT_EQ(stored["payment_type"].Get<std::string>(), "UNSCHEDULED");
}

TEST(PayPalClientTest, ASavedCardOrderLeftApprovedIsCaptured) {
    Fixture f;
    f.Answer(201, kApprovedOrder);
    f.Answer(201, kCapturedOrder);
    Payments::PaymentResult result = f.client->CreatePayment(
        "PAYTOKEN1", 2500, "USD", "idem-6", "", "CUSTID9", RetryPolicy::NoRetry(), true);
    EXPECT_EQ(result.paymentId, "CAPTURE9");
    ASSERT_EQ(f.apiRequests.size(), 2u);
    EXPECT_TRUE(Contains(f.apiRequests[1].url, "/capture"));
    // The capture is its own request, so it has its own id.
    EXPECT_EQ(f.apiRequests[1].headers.at("PayPal-Request-Id"), "idem-6-capture");
}

TEST(PayPalClientTest, ADeclinedRenewalIsAPaymentDeclinedException) {
    Fixture f;
    f.Answer(422, kDeclinedBody);
    EXPECT_THROW(
        f.client->CreatePayment("PAYTOKEN1", 2500, "USD", "k", "", "CUSTID9", RetryPolicy::NoRetry(), true),
        Payments::PaymentDeclinedException);
}

// ---- Customers and saved cards --------------------------------------------

TEST(PayPalClientTest, ACustomerIsAStableMerchantIdAndNothingIsSent) {
    Fixture f;
    Payments::CustomerResult first = f.client->CreateCustomer("idem-7", "a@example.test", "Ada", "Lovelace");
    Payments::CustomerResult again = f.client->CreateCustomer("idem-7", "a@example.test", "Ada", "Lovelace");
    Payments::CustomerResult other = f.client->CreateCustomer("idem-8", "b@example.test", "Bo", "");
    EXPECT_EQ(first.customerId.rfind("mc_", 0), 0u);
    EXPECT_EQ(first.customerId, again.customerId);
    EXPECT_NE(first.customerId, other.customerId);
    EXPECT_LE(first.customerId.size(), 64u);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
    EXPECT_EQ(Json::Value::FromText(first.rawJson)["name"].Get<std::string>(), "Ada Lovelace");
}

TEST(PayPalClientTest, GetCustomerEchoesTheIdBecausePayPalHasNothingToRead) {
    Fixture f;
    EXPECT_EQ(f.client->GetCustomer("mc_abc").customerId, "mc_abc");
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(PayPalClientTest, BeginCardSaveMakesASetupTokenForTheMerchantCustomer) {
    Fixture f;
    f.Answer(201, R"({"id": "SETUP1", "status": "CREATED"})");
    Payments::CardSetup setup = f.client->BeginCardSave("idem-9", "mc_0123");
    EXPECT_EQ(setup.setupId, "SETUP1");
    EXPECT_EQ(setup.clientSecret, "");
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v3/vault/setup-tokens");
    EXPECT_EQ(f.apiRequests[0].headers.at("PayPal-Request-Id"), "idem-9");
    Json::Value body = Body(f.apiRequests[0]);
    EXPECT_EQ(body["customer"]["merchant_customer_id"].Get<std::string>(), "mc_0123");
    EXPECT_FALSE(body["customer"].HasChild("id"));
    EXPECT_EQ(body["payment_source"]["card"]["verification_method"].Get<std::string>(), "SCA_WHEN_REQUIRED");
}

TEST(PayPalClientTest, BeginCardSaveNamesAKnownPayPalCustomerByItsOwnId) {
    Fixture f;
    f.Answer(201, R"({"id": "SETUP2"})");
    f.client->BeginCardSave("idem-10", "PAYPALCUST1");
    Json::Value body = Body(f.apiRequests[0]);
    EXPECT_EQ(body["customer"]["id"].Get<std::string>(), "PAYPALCUST1");
    EXPECT_FALSE(body["customer"].HasChild("merchant_customer_id"));
}

constexpr const char* kSavedToken = R"({
    "id": "PAYTOKEN1", "customer": {"id": "PAYPALCUST1", "merchant_customer_id": "mc_0123"},
    "payment_source": {"card": {"name": "Ada", "last_digits": "1111", "brand": "AMEX", "expiry": "2029-04"}}
})";

TEST(PayPalClientTest, CreateCardTurnsTheSetupTokenIntoAPaymentToken) {
    Fixture f;
    f.Answer(201, kSavedToken);
    Payments::CardResult card = f.client->CreateCard("idem-11", "SETUP1", "mc_0123");

    EXPECT_EQ(card.cardId, "PAYTOKEN1");
    EXPECT_EQ(card.brand, "AMERICAN_EXPRESS");
    EXPECT_EQ(card.last4, "1111");
    EXPECT_EQ(card.expMonth, 4);
    EXPECT_EQ(card.expYear, 2029);
    // PayPal's own customer id is in the raw answer, for the app to keep.
    EXPECT_TRUE(Contains(card.rawJson, "PAYPALCUST1"));
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v3/vault/payment-tokens");
    Json::Value body = Body(f.apiRequests[0]);
    EXPECT_EQ(body["payment_source"]["token"]["id"].Get<std::string>(), "SETUP1");
    EXPECT_EQ(body["payment_source"]["token"]["type"].Get<std::string>(), "SETUP_TOKEN");
}

TEST(PayPalClientTest, ACardSetUpForAnotherCustomerIsDeletedAndRefused) {
    Fixture f;
    f.Answer(201, kSavedToken);
    f.Answer(204, "");
    try {
        f.client->CreateCard("idem-12", "SETUP1", "mc_SOMEONEELSE");
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "customer_mismatch");
    }
    ASSERT_EQ(f.apiRequests.size(), 2u);
    EXPECT_EQ(f.apiRequests[1].method, "DELETE");
    EXPECT_EQ(f.apiRequests[1].url, "https://api-m.sandbox.paypal.com/v3/vault/payment-tokens/PAYTOKEN1");
}

TEST(PayPalClientTest, ACardForAKnownPayPalCustomerMustBeThatCustomers) {
    Fixture f;
    f.Answer(201, kSavedToken);
    EXPECT_NO_THROW(f.client->CreateCard("idem-13", "SETUP1", "PAYPALCUST1"));
    f.Answer(201, kSavedToken);
    f.Answer(204, "");
    EXPECT_THROW(f.client->CreateCard("idem-14", "SETUP1", "PAYPALCUST2"), Payments::InvalidRequestException);
}

TEST(PayPalClientTest, CreateCardRefusesAnEmptySource) {
    Fixture f;
    EXPECT_THROW(f.client->CreateCard("k", "", "mc_1"), Payments::InvalidRequestException);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(PayPalClientTest, ListCardsReadsTheCustomersPaymentTokens) {
    Fixture f;
    f.Answer(200, R"({"customer": {"id": "PAYPALCUST1"}, "payment_tokens": [
        {"id": "PT1", "payment_source": {"card": {"last_digits": "4242", "brand": "VISA", "expiry": "2030-12"}}},
        {"id": "PT2", "payment_source": {"paypal": {"email_address": "a@example.test"}}}
    ]})");
    std::vector<Payments::CardInfo> cards = f.client->ListCards("PAYPALCUST1");
    // The wallet token isn't a card.
    ASSERT_EQ(cards.size(), 1u);
    EXPECT_EQ(cards[0].cardId, "PT1");
    EXPECT_EQ(cards[0].brand, "VISA");
    EXPECT_EQ(cards[0].last4, "4242");
    EXPECT_EQ(cards[0].expMonth, 12);
    EXPECT_EQ(cards[0].expYear, 2030);
    EXPECT_TRUE(cards[0].enabled);
    EXPECT_TRUE(Contains(f.apiRequests[0].url, "customer_id=PAYPALCUST1"));
}

TEST(PayPalClientTest, ListCardsCannotAskByAMerchantId) {
    Fixture f;
    try {
        f.client->ListCards("mc_0123");
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "customer_not_listable");
    }
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(PayPalClientTest, DisableCardDeletesThePaymentToken) {
    Fixture f;
    f.Answer(204, "");
    f.client->DisableCard("PAYTOKEN1");
    EXPECT_EQ(f.apiRequests[0].method, "DELETE");
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v3/vault/payment-tokens/PAYTOKEN1");
    EXPECT_TRUE(f.apiRequests[0].body.empty());
}

// ---- Refunds --------------------------------------------------------------

TEST(PayPalClientTest, RefundPaymentRefundsTheCapture) {
    Fixture f;
    f.Answer(201, R"({"id": "REFUND1", "status": "COMPLETED", "amount": {"currency_code": "USD", "value": "10.00"}})");
    Payments::RefundResult refund = f.client->RefundPayment(
        "CAPTURE9", 1000, "USD", "idem-15", "Class cancelled", RetryPolicy::NoRetry());

    EXPECT_EQ(refund.refundId, "REFUND1");
    EXPECT_EQ(refund.status, "COMPLETED");
    EXPECT_EQ(refund.amountCents, 1000);
    EXPECT_EQ(refund.currency, "USD");
    EXPECT_EQ(f.apiRequests[0].url, "https://api-m.sandbox.paypal.com/v2/payments/captures/CAPTURE9/refund");
    EXPECT_EQ(f.apiRequests[0].headers.at("PayPal-Request-Id"), "idem-15");
    Json::Value body = Body(f.apiRequests[0]);
    EXPECT_EQ(body["amount"]["value"].Get<std::string>(), "10.00");
    EXPECT_EQ(body["amount"]["currency_code"].Get<std::string>(), "USD");
    EXPECT_EQ(body["note_to_payer"].Get<std::string>(), "Class cancelled");
}

TEST(PayPalClientTest, ARefundWithNoReasonSendsNoNote) {
    Fixture f;
    f.Answer(201, R"({"id": "REFUND2", "status": "PENDING"})");
    Payments::RefundResult refund = f.client->RefundPayment("CAPTURE9", 500, "USD", "k", "", RetryPolicy::NoRetry());
    EXPECT_EQ(refund.status, "PENDING");
    EXPECT_EQ(refund.amountCents, 500);
    EXPECT_FALSE(Body(f.apiRequests[0]).HasChild("note_to_payer"));
}

TEST(PayPalClientTest, ALongRefundReasonIsCutToWhatPayPalTakes) {
    Fixture f;
    f.Answer(201, R"({"id": "REFUND3", "status": "COMPLETED"})");
    f.client->RefundPayment("CAPTURE9", 500, "USD", "k", std::string(400, 'x'), RetryPolicy::NoRetry());
    EXPECT_EQ(Body(f.apiRequests[0])["note_to_payer"].Get<std::string>().size(), 255u);
}

TEST(PayPalClientTest, ARefundPayPalCancelsIsCanceled) {
    Fixture f;
    f.Answer(201, R"({"id": "REFUND4", "status": "CANCELLED"})");
    EXPECT_EQ(f.client->RefundPayment("CAPTURE9", 500, "USD", "k", "", RetryPolicy::NoRetry()).status, "CANCELED");
}

TEST(PayPalClientTest, ARefundBiggerThanTheCaptureIsAnInvalidRequest) {
    Fixture f;
    f.Answer(422, R"({"name": "UNPROCESSABLE_ENTITY", "message": "x",
        "details": [{"issue": "REFUND_AMOUNT_EXCEEDED", "description": "The refund amount must be less than or equal to the capture amount that has not yet been refunded."}]})");
    try {
        f.client->RefundPayment("CAPTURE9", 99999, "USD", "k", "", RetryPolicy::NoRetry());
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "REFUND_AMOUNT_EXCEEDED");
    }
}

// ---- Failures and retries ---------------------------------------------------

TEST(PayPalClientTest, AccountNotApprovedForCardsIsAnAuthenticationException) {
    Fixture f;
    f.Answer(403, R"({"name": "NOT_AUTHORIZED", "message": "Authorization failed due to insufficient permissions.",
        "details": [{"issue": "PERMISSION_DENIED", "description": "You do not have permission to access or perform operations on this resource."}]})");
    try {
        f.extras->CreateOrder(100, "USD", "k", "");
        FAIL() << "expected a refusal";
    } catch (const Payments::AuthenticationException& e) {
        EXPECT_EQ(e.GetCode(), "PERMISSION_DENIED");
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Authentication);
    }
}

TEST(PayPalClientTest, AServerErrorIsRetriedWithTheSameRequestId) {
    Fixture f;
    f.Answer(500, R"({"name": "INTERNAL_SERVER_ERROR", "message": "oops"})");
    f.Answer(201, R"({"id": "REFUND5", "status": "COMPLETED"})");
    Payments::RefundResult refund = f.client->RefundPayment("CAPTURE9", 500, "USD", "same-key", "", FastRetries(2));
    EXPECT_EQ(refund.refundId, "REFUND5");
    ASSERT_EQ(f.apiRequests.size(), 2u);
    EXPECT_EQ(f.apiRequests[0].headers.at("PayPal-Request-Id"), "same-key");
    EXPECT_EQ(f.apiRequests[1].headers.at("PayPal-Request-Id"), "same-key");
}

TEST(PayPalClientTest, ALostConnectionIsRetriedThenGivenUp) {
    Fixture f;
    f.AnswerConnectionLost();
    f.AnswerConnectionLost();
    f.AnswerConnectionLost();
    EXPECT_THROW(
        f.client->RefundPayment("CAPTURE9", 500, "USD", "k", "", FastRetries(2)),
        Payments::NetworkException);
    EXPECT_EQ(f.apiRequests.size(), 3u);
}

TEST(PayPalClientTest, ARateLimitIsRetriedAndThenReported) {
    Fixture f;
    f.Answer(429, R"({"name": "RATE_LIMIT_REACHED", "message": "Too many requests."})");
    f.Answer(429, R"({"name": "RATE_LIMIT_REACHED", "message": "Too many requests."})");
    EXPECT_THROW(
        f.client->RefundPayment("CAPTURE9", 500, "USD", "k", "", FastRetries(1)),
        Payments::RateLimitException);
    EXPECT_EQ(f.apiRequests.size(), 2u);
}

TEST(PayPalClientTest, ABadRequestIsNotRetried) {
    Fixture f;
    f.Answer(400, R"({"name": "INVALID_REQUEST", "message": "Request is not well-formed.",
        "details": [{"field": "/purchase_units/0/amount/value", "issue": "INVALID_PARAMETER_VALUE"}]})");
    try {
        f.client->RefundPayment("CAPTURE9", 500, "USD", "k", "", FastRetries(3));
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "INVALID_PARAMETER_VALUE");
        EXPECT_EQ(e.GetField(), "/purchase_units/0/amount/value");
    }
    EXPECT_EQ(f.apiRequests.size(), 1u);
}

// ---- A try nobody answered, then one refused for another reason ------------

constexpr const char* kPayPalDown = R"({"name": "INTERNAL_SERVER_ERROR", "message": "oops"})";
constexpr const char* kPayPalRateLimited =
    R"({"name": "RATE_LIMIT_REACHED", "message": "Too many requests."})";
constexpr const char* kPayPalTokenRefused =
    R"({"name": "AUTHENTICATION_FAILURE", "message": "Authentication failed."})";

// A renewal: one POST that charges a saved card.
Payments::PaymentResult ChargeSavedCard(Fixture& f, int maxRetries) {
    return f.client->CreatePayment(
        "PAYTOKEN1", 2500, "USD", "k", "", "CUSTID9", FastRetries(maxRetries), true);
}

TEST(PayPalClientTest, ALostConnectionThenRateLimitedIsStillUnanswered) {
    Fixture f;
    f.AnswerConnectionLost();
    f.Answer(429, kPayPalRateLimited);
    f.Answer(429, kPayPalRateLimited);
    try {
        ChargeSavedCard(f, 2);
        FAIL() << "expected the lost connection";
    } catch (const Payments::NetworkException& e) {
        EXPECT_TRUE(Contains(e.what(), "connection reset")) << e.what();
    }
    EXPECT_EQ(f.apiRequests.size(), 3u);
}

TEST(PayPalClientTest, ACaptureWithAServerErrorThenRateLimitedIsStillUnanswered) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.Answer(500, kPayPalDown);
    f.Answer(429, kPayPalRateLimited);
    EXPECT_THROW(
        f.client->CreatePayment(
            "ORDER17CHARS000001", 2500, "USD", "k", "", "", FastRetries(1), false),
        Payments::ServerException);
    EXPECT_EQ(f.apiRequests.size(), 3u);
}

TEST(PayPalClientTest, ALookupThatIsRateLimitedAtLastIsARateLimit) {
    // Reading the order charges nothing, so there is no charge to wonder about.
    Fixture f;
    f.Answer(500, kPayPalDown);
    f.Answer(429, kPayPalRateLimited);
    EXPECT_THROW(
        f.client->CreatePayment(
            "ORDER17CHARS000001", 2500, "USD", "k", "", "", FastRetries(1), false),
        Payments::RateLimitException);
    EXPECT_EQ(f.apiRequests.size(), 2u);
}

TEST(PayPalClientTest, AServerErrorThenARefusedRequestIsStillUnanswered) {
    Fixture f;
    f.Answer(500, kPayPalDown);
    f.Answer(422, R"({"name": "UNPROCESSABLE_ENTITY", "details": [{"issue": "ORDER_ALREADY_CAPTURED"}]})");
    EXPECT_THROW(ChargeSavedCard(f, 3), Payments::ServerException);
    EXPECT_EQ(f.apiRequests.size(), 2u);
}

TEST(PayPalClientTest, AnUnansweredTryIsRememberedAcrossANewToken) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(100, "USD", "a", "");  // so the token is a cached one

    f.Answer(500, kPayPalDown);
    f.Answer(401, kPayPalTokenRefused);
    f.Answer(429, kPayPalRateLimited);
    f.Answer(429, kPayPalRateLimited);
    EXPECT_THROW(ChargeSavedCard(f, 1), Payments::ServerException);
    EXPECT_EQ(f.tokenRequests, 2);
    EXPECT_EQ(f.apiRequests.size(), 5u);
}

TEST(PayPalClientTest, AnUnansweredTryIsRememberedWhenNoNewTokenIsGiven) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.extras->CreateOrder(100, "USD", "a", "");  // so the token is a cached one

    f.Answer(500, kPayPalDown);
    f.Answer(401, kPayPalTokenRefused);
    f.tokenStatus = 401;
    EXPECT_THROW(ChargeSavedCard(f, 1), Payments::ServerException);
    EXPECT_EQ(f.tokenRequests, 2);
}

TEST(PayPalClientTest, AnUnansweredTryIsRememberedWhenANewTokenIsRefusedToo) {
    Fixture f;
    f.Answer(500, kPayPalDown);
    f.Answer(401, kPayPalTokenRefused);
    EXPECT_THROW(ChargeSavedCard(f, 1), Payments::ServerException);
    EXPECT_EQ(f.tokenRequests, 1);
}

TEST(PayPalClientTest, ADeclineOrSuccessSettlesATryNobodyAnswered) {
    Fixture declined;
    declined.Answer(500, kPayPalDown);
    declined.Answer(422, kDeclinedBody);
    EXPECT_THROW(ChargeSavedCard(declined, 3), Payments::PaymentDeclinedException);

    Fixture paid;
    paid.AnswerConnectionLost();
    paid.Answer(201, kCapturedOrder);
    EXPECT_EQ(ChargeSavedCard(paid, 3).paymentId, "CAPTURE9");
}

TEST(PayPalClientTest, AChargeWhoseAnswerCannotBeReadIsUnanswered) {
    // A page from something in between, a success cut short, and no body at all.
    for (const char* body : {"<html>oops", R"({"id": "ORDER17CHARS0)", "", "null"}) {
        Fixture once;
        once.Answer(200, body);
        EXPECT_THROW(ChargeSavedCard(once, 0), Payments::ServerException) << body;

        Fixture lostFirst;
        lostFirst.AnswerConnectionLost();
        lostFirst.Answer(200, body);
        EXPECT_THROW(ChargeSavedCard(lostFirst, 1), Payments::ServerException) << body;

        Fixture rateLimitedAfter;
        rateLimitedAfter.Answer(200, body);
        rateLimitedAfter.Answer(429, kPayPalRateLimited);
        EXPECT_THROW(ChargeSavedCard(rateLimitedAfter, 1), Payments::ServerException) << body;
    }
}

TEST(PayPalClientTest, ACaptureWhoseAnswerCannotBeReadIsTriedAgainWithTheSameKey) {
    Fixture f;
    f.Answer(200, kApprovedOrder);
    f.Answer(200, "<html>oops");
    f.Answer(201, kCapturedOrder);
    Payments::PaymentResult result = f.client->CreatePayment(
        "ORDER17CHARS000001", 2500, "USD", "k", "", "", FastRetries(1), false);
    EXPECT_EQ(result.paymentId, "CAPTURE9");
    ASSERT_EQ(f.apiRequests.size(), 3u);
    EXPECT_EQ(f.apiRequests[1].headers.at("PayPal-Request-Id"), "k");
    EXPECT_EQ(f.apiRequests[2].headers.at("PayPal-Request-Id"), "k");
}

TEST(PayPalClientTest, ARefundNobodyAnsweredThenRateLimitedIsStillUnanswered) {
    Fixture f;
    f.Answer(500, kPayPalDown);
    f.Answer(429, kPayPalRateLimited);
    EXPECT_THROW(
        f.client->RefundPayment("CAPTURE9", 500, "USD", "k", "", FastRetries(1)),
        Payments::ServerException);
}

// ---- Test connection -------------------------------------------------------

TEST(PayPalClientTest, TestConnectionPassesWhenPayPalGivesAToken) {
    Fixture f;
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.accountName, "APP-80W284485P519543T");
    EXPECT_TRUE(result.error.empty());
    EXPECT_EQ(f.tokenRequests, 1);
}

TEST(PayPalClientTest, TestConnectionAsksForAFreshTokenEachTime) {
    Fixture f;
    f.client->TestConnection();
    f.client->TestConnection();
    EXPECT_EQ(f.tokenRequests, 2);
}

TEST(PayPalClientTest, TestConnectionShowsPayPalsOwnWordsWhenTheKeysAreRefused) {
    Fixture f;
    f.tokenStatus = 401;
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.error, "Client Authentication failed");
}

TEST(PayPalClientTest, TestConnectionDoesNotThrowWhenPayPalCannotBeReached) {
    Fixture f;
    f.http->SetResponseHandler([](const Http::HttpRequest&) -> Http::HttpResponse {
        throw std::runtime_error("could not resolve host");
    });
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(Contains(result.error, "Could not reach PayPal"));
}

// ---- Webhook verification --------------------------------------------------

PayPalExtras::WebhookHeaders SomeHeaders() {
    PayPalExtras::WebhookHeaders headers;
    headers.transmissionId = "69cd13f0-d67a-11e5-baa3-778b53f4ae55";
    headers.transmissionTime = "2026-12-20T10:00:00Z";
    headers.transmissionSig = "lmI6GGsz+abc=";
    headers.certUrl = "https://api.sandbox.paypal.com/v1/notifications/certs/CERT-360caa42";
    headers.authAlgo = "SHA256withRSA";
    return headers;
}

TEST(PayPalClientTest, PayPalIsAskedToVerifyTheEventExactlyAsItArrived) {
    Fixture f;
    f.Answer(200, R"({"verification_status": "SUCCESS"})");
    // Key order and spacing that a re-written copy would lose.
    const std::string raw = R"({"resource" :{"id":"CAP-1","amount":{"value":"10.00"}}, "id":"WH-1","event_type":"PAYMENT.CAPTURE.COMPLETED"})";

    EXPECT_TRUE(f.extras->VerifyWebhook(SomeHeaders(), raw, "WEBHOOKID1"));

    const Http::HttpRequest& request = f.apiRequests[0];
    EXPECT_EQ(request.url, "https://api-m.sandbox.paypal.com/v1/notifications/verify-webhook-signature");
    EXPECT_TRUE(Contains(request.body, "\"webhook_event\":" + raw));
    Json::Value body = Body(request);
    EXPECT_EQ(body["webhook_id"].Get<std::string>(), "WEBHOOKID1");
    EXPECT_EQ(body["transmission_id"].Get<std::string>(), "69cd13f0-d67a-11e5-baa3-778b53f4ae55");
    EXPECT_EQ(body["transmission_sig"].Get<std::string>(), "lmI6GGsz+abc=");
    EXPECT_EQ(body["auth_algo"].Get<std::string>(), "SHA256withRSA");
    EXPECT_EQ(body["cert_url"].Get<std::string>(), "https://api.sandbox.paypal.com/v1/notifications/certs/CERT-360caa42");
}

TEST(PayPalClientTest, AnEventPayPalDoesNotVouchForIsNotVerified) {
    Fixture f;
    f.Answer(200, R"({"verification_status": "FAILURE"})");
    EXPECT_FALSE(f.extras->VerifyWebhook(SomeHeaders(), R"({"id":"WH-1"})", "WEBHOOKID1"));
}

TEST(PayPalClientTest, AWebhookCheckSaysWhatItsLastTrySaidAfterOneNobodyAnswered) {
    // Checking an event changes nothing at PayPal, so PayPal's answer about it
    // is what counts, however the first try went.
    Fixture malformed;
    malformed.Answer(503, kPayPalDown);
    malformed.Answer(400, R"({"name": "VALIDATION_ERROR", "message": "Invalid data."})");
    EXPECT_THROW(
        malformed.extras->VerifyWebhook(SomeHeaders(), R"({"id":"WH-1"})", "WEBHOOKID1"),
        Payments::InvalidRequestException);

    Fixture refusedKeys;
    refusedKeys.AnswerConnectionLost();
    refusedKeys.Answer(403, R"({"name": "NOT_AUTHORIZED", "message": "Not allowed."})");
    EXPECT_THROW(
        refusedKeys.extras->VerifyWebhook(SomeHeaders(), R"({"id":"WH-1"})", "WEBHOOKID1"),
        Payments::AuthenticationException);
}

TEST(PayPalClientTest, AnEventWithAHeaderMissingIsNotEvenSent) {
    for (int which = 0; which < 5; ++which) {
        Fixture f;
        PayPalExtras::WebhookHeaders headers = SomeHeaders();
        std::string* fields[] = {&headers.transmissionId, &headers.transmissionTime, &headers.transmissionSig,
                                 &headers.certUrl, &headers.authAlgo};
        fields[which]->clear();
        EXPECT_FALSE(f.extras->VerifyWebhook(headers, R"({"id":"WH-1"})", "WEBHOOKID1")) << which;
        EXPECT_EQ(f.http->GetRequestCount(), 0u) << which;
    }
}

TEST(PayPalClientTest, NoWebhookIdOrNoBodyVerifiesNothing) {
    Fixture f;
    EXPECT_FALSE(f.extras->VerifyWebhook(SomeHeaders(), R"({"id":"WH-1"})", ""));
    EXPECT_FALSE(f.extras->VerifyWebhook(SomeHeaders(), "", "WEBHOOKID1"));
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(PayPalClientTest, ABrokenSignatureHeaderCannotInjectIntoTheRequest) {
    Fixture f;
    f.Answer(200, R"({"verification_status": "FAILURE"})");
    PayPalExtras::WebhookHeaders headers = SomeHeaders();
    headers.transmissionSig = R"(x","webhook_id":"ATTACKERS)";
    f.extras->VerifyWebhook(headers, R"({"id":"WH-1"})", "WEBHOOKID1");
    Json::Value body = Body(f.apiRequests[0]);
    EXPECT_EQ(body["webhook_id"].Get<std::string>(), "WEBHOOKID1");
    EXPECT_EQ(body["transmission_sig"].Get<std::string>(), R"(x","webhook_id":"ATTACKERS)");
}

TEST(PayPalClientTest, AsPayPalExtrasIsNullForAnotherProcessorsClient) {
    EXPECT_EQ(AsPayPalExtras(nullptr), nullptr);
    EXPECT_EQ(AsPayPalExtras(Payments::Test::MakeTestProcessorClient(Payments::Processor::Stripe)), nullptr);
}

}  // namespace
}  // namespace PayPal
