#include "stripe_client.h"

#include <gtest/gtest.h>

#include <set>

#include "util/http/http_client_test_util.h"

namespace Stripe {
namespace {

using Payments::RetryPolicy;

struct Fixture {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    Payments::ProcessorClientPtr client = MakeStripeClient(http, "sk_test_abc123");
};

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

constexpr const char* kSucceededIntent = R"({
    "id": "pi_123", "object": "payment_intent", "status": "succeeded",
    "amount": 2500, "amount_received": 2500, "currency": "usd"
})";

constexpr const char* kDeclinedBody = R"({"error": {
    "type": "card_error", "code": "card_declined", "decline_code": "generic_decline",
    "message": "Your card was declined."
}})";

// ---- Payments ------------------------------------------------------------

TEST(StripeClientTest, IsTheStripeProcessor) {
    Fixture f;
    EXPECT_EQ(f.client->GetProcessor(), Payments::Processor::Stripe);
}

TEST(StripeClientTest, CreatePaymentSendsAFormEncodedConfirmedPaymentIntent) {
    Fixture f;
    f.http->SetNextResponse(200, kSucceededIntent);

    Payments::PaymentResult result = f.client->CreatePayment(
        "pm_card1", 2500, "USD", "idem-1", "Drop-in class", "cus_9", RetryPolicy::NoRetry(), false);

    EXPECT_EQ(result.paymentId, "pi_123");
    EXPECT_EQ(result.status, "COMPLETED");
    EXPECT_EQ(result.amountCents, 2500);
    EXPECT_EQ(result.currency, "USD");

    ASSERT_EQ(f.http->GetRequestCount(), 1u);
    const Http::HttpRequest& request = f.http->GetRequests()[0];
    EXPECT_EQ(request.url, "https://api.stripe.com/v1/payment_intents");
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.headers.at("Authorization"), "Bearer sk_test_abc123");
    EXPECT_EQ(request.headers.at("Content-Type"), "application/x-www-form-urlencoded");
    EXPECT_EQ(request.headers.at("Idempotency-Key"), "idem-1");
    EXPECT_EQ(request.headers.at("Stripe-Version"), std::string(StripeApiVersion()));
    EXPECT_GT(request.timeoutMilliseconds, 0);
    EXPECT_GT(request.connectTimeoutMilliseconds, 0);
    EXPECT_TRUE(Contains(request.body, "amount=2500"));
    EXPECT_TRUE(Contains(request.body, "currency=usd"));
    EXPECT_TRUE(Contains(request.body, "payment_method=pm_card1"));
    EXPECT_TRUE(Contains(request.body, "confirm=true"));
    EXPECT_TRUE(Contains(request.body, "customer=cus_9"));
    EXPECT_TRUE(Contains(request.body, "description=Drop-in%20class"));
    EXPECT_TRUE(Contains(request.body, "automatic_payment_methods[allow_redirects]=never"));
    EXPECT_FALSE(Contains(request.body, "off_session"));
}

TEST(StripeClientTest, ARenewalIsOffSession) {
    Fixture f;
    f.http->SetNextResponse(200, kSucceededIntent);
    f.client->CreatePayment("pm_card1", 2500, "USD", "idem-2", "", "cus_9", RetryPolicy::NoRetry(), true);
    EXPECT_TRUE(Contains(f.http->GetRequests()[0].body, "off_session=true"));
}

TEST(StripeClientTest, ACheckoutWithNoCustomerSendsNone) {
    Fixture f;
    f.http->SetNextResponse(200, kSucceededIntent);
    f.client->CreatePayment("pm_card1", 2500, "USD", "idem-3", "", "", RetryPolicy::NoRetry(), false);
    EXPECT_FALSE(Contains(f.http->GetRequests()[0].body, "customer="));
}

TEST(StripeClientTest, ADeclinedCardIsAPaymentDeclinedException) {
    Fixture f;
    f.http->SetNextResponse(402, kDeclinedBody);

    try {
        f.client->CreatePayment("pm_bad", 2500, "USD", "idem-4", "", "cus_9", RetryPolicy::NoRetry(), true);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        // The decline code says why, as Square's code does.
        EXPECT_EQ(e.GetCode(), "generic_decline");
        EXPECT_EQ(e.GetDetail(), "Your card was declined.");
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Declined);
    }
    // A decline is final: it is not retried.
    EXPECT_EQ(f.http->GetRequestCount(), 1u);
}

TEST(StripeClientTest, APaymentThatNeedsTheCustomerToAuthenticateIsADecline) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"pi_5","status":"requires_action","amount":100,"currency":"usd"})");
    try {
        f.client->CreatePayment("pm_3ds", 100, "USD", "idem-5", "", "cus_9", RetryPolicy::NoRetry(), true);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "authentication_required");
    }
}

TEST(StripeClientTest, AnOnSessionPaymentThatNeedsAuthenticationHandsBackTheClientSecret) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"pi_6","status":"requires_action","amount":4200,
        "currency":"usd","client_secret":"pi_6_secret_abc","next_action":{"type":"use_stripe_sdk"}})");

    Payments::PaymentResult result =
        f.client->CreatePayment("pm_3ds", 4200, "USD", "idem-6", "", "cus_9", RetryPolicy::NoRetry(), false);

    EXPECT_EQ(result.paymentId, "pi_6");
    EXPECT_EQ(result.status, "REQUIRES_ACTION");
    EXPECT_EQ(result.clientSecret, "pi_6_secret_abc");
    EXPECT_EQ(result.amountCents, 4200);
    EXPECT_EQ(result.currency, "USD");
}

TEST(StripeClientTest, EachStripeStatusMapsToOurs) {
    struct Case { const char* stripe; const char* ours; };
    for (const Case& c : {Case{"succeeded", "COMPLETED"}, Case{"requires_capture", "APPROVED"},
                          Case{"processing", "PENDING"}, Case{"canceled", "CANCELED"}}) {
        Fixture f;
        f.http->SetNextResponse(200, std::string(R"({"id":"pi_1","amount":100,"currency":"usd","status":")") +
            c.stripe + "\"}");
        EXPECT_EQ(f.client->CreatePayment("pm", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false).status,
            c.ours) << c.stripe;
    }
}

TEST(StripeClientTest, AnInvalidRequestNamesTheField) {
    Fixture f;
    f.http->SetNextResponse(400, R"({"error":{"type":"invalid_request_error","code":"parameter_invalid_integer",
        "message":"Invalid integer: abc","param":"amount"}})");
    try {
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL();
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetField(), "amount");
        EXPECT_EQ(e.GetCode(), "parameter_invalid_integer");
    }
}

TEST(StripeClientTest, AWrongKeyIsAnAuthenticationError) {
    Fixture f;
    f.http->SetNextResponse(401, R"({"error":{"type":"invalid_request_error",
        "message":"Invalid API Key provided: sk_test_****c123"}})");
    EXPECT_THROW(
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::AuthenticationException);
}

TEST(StripeClientTest, ARateLimitIsRetriedThenSucceeds) {
    Fixture f;
    f.http->QueueResponse(429, R"({"error":{"type":"rate_limit_error","message":"Slow down"}})");
    f.http->QueueResponse(200, kSucceededIntent);
    Payments::PaymentResult result =
        f.client->CreatePayment("pm", 2500, "USD", "same-key", "", "", FastRetries(2), false);
    EXPECT_EQ(result.status, "COMPLETED");
    ASSERT_EQ(f.http->GetRequestCount(), 2u);
    // Both attempts carry the one idempotency key, so Stripe never runs it twice.
    EXPECT_EQ(f.http->GetRequests()[0].headers.at("Idempotency-Key"), "same-key");
    EXPECT_EQ(f.http->GetRequests()[1].headers.at("Idempotency-Key"), "same-key");
}

TEST(StripeClientTest, ARateLimitThatNeverEndsIsRaisedAfterTheRetries) {
    Fixture f;
    for (int i = 0; i < 3; ++i) {
        f.http->QueueResponse(429, R"({"error":{"type":"rate_limit_error","message":"Slow down"}})");
    }
    EXPECT_THROW(
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(2), false),
        Payments::RateLimitException);
    EXPECT_EQ(f.http->GetRequestCount(), 3u);
}

TEST(StripeClientTest, AStripeServerErrorIsRetriedThenRaised) {
    Fixture f;
    for (int i = 0; i < 2; ++i) {
        f.http->QueueResponse(503, R"({"error":{"type":"api_error","message":"Down for a moment"}})");
    }
    EXPECT_THROW(
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(1), false),
        Payments::ServerException);
    EXPECT_EQ(f.http->GetRequestCount(), 2u);
}

TEST(StripeClientTest, AGatewayPageThatIsNotJsonIsStillAServerError) {
    Fixture f;
    f.http->SetNextResponse(502, "<html>Bad gateway</html>");
    EXPECT_THROW(
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::ServerException);
}

TEST(StripeClientTest, ALostConnectionIsANetworkErrorAfterTheRetries) {
    Fixture f;
    f.http->QueueError("connection reset");
    f.http->QueueError("connection reset");
    EXPECT_THROW(
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(1), false),
        Payments::NetworkException);
    EXPECT_EQ(f.http->GetRequestCount(), 2u);
}

// ---- A try nobody answered, then one refused for another reason ------------

constexpr const char* kStripeDown = R"({"error":{"type":"api_error","message":"Down for a moment"}})";
constexpr const char* kStripeRateLimited =
    R"({"error":{"type":"rate_limit_error","message":"Slow down"}})";

TEST(StripeClientTest, ALostConnectionThenRateLimitedIsStillUnanswered) {
    Fixture f;
    f.http->QueueError("connection reset");
    f.http->QueueResponse(429, kStripeRateLimited);
    f.http->QueueResponse(429, kStripeRateLimited);
    try {
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(2), false);
        FAIL() << "expected the lost connection";
    } catch (const Payments::NetworkException& e) {
        EXPECT_TRUE(Contains(e.what(), "connection reset")) << e.what();
    }
    EXPECT_EQ(f.http->GetRequestCount(), 3u);
}

TEST(StripeClientTest, AServerErrorThenRateLimitedIsStillUnanswered) {
    Fixture f;
    f.http->QueueResponse(503, kStripeDown);
    f.http->QueueResponse(429, kStripeRateLimited);
    try {
        f.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(1), false);
        FAIL() << "expected the server error";
    } catch (const Payments::ServerException& e) {
        EXPECT_EQ(e.GetDetail(), "Down for a moment");
    }
    EXPECT_EQ(f.http->GetRequestCount(), 2u);
}

TEST(StripeClientTest, ALostConnectionThenRefusedKeysOrRequestIsStillUnanswered) {
    // 409: the first try is still running at Stripe under the same key.
    for (int statusCode : {401, 409}) {
        Fixture f;
        f.http->QueueError("connection reset");
        f.http->QueueResponse(statusCode,
            R"({"error":{"type":"invalid_request_error","message":"no"}})");
        EXPECT_THROW(
            f.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(3), false),
            Payments::NetworkException) << statusCode;
        EXPECT_EQ(f.http->GetRequestCount(), 2u) << statusCode;
    }
}

TEST(StripeClientTest, ADeclineOrSuccessSettlesATryNobodyAnswered) {
    Fixture declined;
    declined.http->QueueResponse(503, kStripeDown);
    declined.http->QueueResponse(402, kDeclinedBody);
    EXPECT_THROW(
        declined.client->CreatePayment("pm", 1, "USD", "k", "", "", FastRetries(3), false),
        Payments::PaymentDeclinedException);

    Fixture paid;
    paid.http->QueueError("connection reset");
    paid.http->QueueResponse(200, kSucceededIntent);
    EXPECT_EQ(
        paid.client->CreatePayment("pm", 2500, "USD", "k", "", "", FastRetries(3), false).paymentId,
        "pi_123");
}

TEST(StripeClientTest, AChargeWhoseAnswerCannotBeReadIsUnanswered) {
    const auto charge = [](Fixture& f, int maxRetries) {
        return f.client->CreatePayment(
            "pm", 2500, "USD", "k", "", "", FastRetries(maxRetries), false);
    };
    // A page from something in between, a success cut short, and no body at all.
    for (const char* body : {"<html>oops", R"({"id": "pi_1)", "", "null"}) {
        Fixture once;
        once.http->QueueResponse(200, body);
        EXPECT_THROW(charge(once, 0), Payments::ServerException) << body;

        Fixture lostFirst;
        lostFirst.http->QueueError("connection reset");
        lostFirst.http->QueueResponse(200, body);
        EXPECT_THROW(charge(lostFirst, 1), Payments::ServerException) << body;

        Fixture rateLimitedAfter;
        rateLimitedAfter.http->QueueResponse(200, body);
        rateLimitedAfter.http->QueueResponse(429, kStripeRateLimited);
        EXPECT_THROW(charge(rateLimitedAfter, 1), Payments::ServerException) << body;

        Fixture paidAfter;
        paidAfter.http->QueueResponse(200, body);
        paidAfter.http->QueueResponse(200, kSucceededIntent);
        EXPECT_EQ(charge(paidAfter, 1).paymentId, "pi_123") << body;
        ASSERT_EQ(paidAfter.http->GetRequestCount(), 2u) << body;
        EXPECT_EQ(paidAfter.http->GetRequests()[1].headers.at("Idempotency-Key"), "k") << body;
    }
}

TEST(StripeClientTest, ARefundNobodyAnsweredThenRateLimitedIsStillUnanswered) {
    Fixture f;
    f.http->QueueResponse(503, kStripeDown);
    f.http->QueueResponse(429, kStripeRateLimited);
    EXPECT_THROW(
        f.client->RefundPayment("pi_1", 100, "USD", "k", "", FastRetries(1)),
        Payments::ServerException);
}

// ---- Customers -----------------------------------------------------------

TEST(StripeClientTest, CreateCustomerSendsEmailAndFullName) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"cus_1","email":"a@example.com"})");
    Payments::CustomerResult customer = f.client->CreateCustomer("idem-c", "a@example.com", "Ada", "Lovelace");
    EXPECT_EQ(customer.customerId, "cus_1");
    const Http::HttpRequest& request = f.http->GetRequests()[0];
    EXPECT_EQ(request.url, "https://api.stripe.com/v1/customers");
    EXPECT_TRUE(Contains(request.body, "email=a%40example.com"));
    EXPECT_TRUE(Contains(request.body, "name=Ada%20Lovelace"));
    EXPECT_EQ(request.headers.at("Idempotency-Key"), "idem-c");
}

TEST(StripeClientTest, GetCustomerReadsTheCustomerAndRefusesADeletedOne) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"cus_1"})");
    EXPECT_EQ(f.client->GetCustomer("cus_1").customerId, "cus_1");
    EXPECT_EQ(f.http->GetRequests()[0].method, "GET");
    EXPECT_EQ(f.http->GetRequests()[0].url, "https://api.stripe.com/v1/customers/cus_1");
    EXPECT_TRUE(f.http->GetRequests()[0].body.empty());
    EXPECT_EQ(f.http->GetRequests()[0].headers.count("Idempotency-Key"), 0u);

    f.http->SetNextResponse(200, R"({"id":"cus_1","deleted":true})");
    EXPECT_THROW(f.client->GetCustomer("cus_1"), Payments::InvalidRequestException);
}

// ---- Saving a card -------------------------------------------------------

TEST(StripeClientTest, BeginCardSaveCreatesAnOffSessionSetupIntent) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"seti_1","client_secret":"seti_1_secret_xyz"})");
    Payments::CardSetup setup = f.client->BeginCardSave("idem-s", "cus_1");
    EXPECT_EQ(setup.setupId, "seti_1");
    EXPECT_EQ(setup.clientSecret, "seti_1_secret_xyz");
    const Http::HttpRequest& request = f.http->GetRequests()[0];
    EXPECT_EQ(request.url, "https://api.stripe.com/v1/setup_intents");
    EXPECT_TRUE(Contains(request.body, "customer=cus_1"));
    EXPECT_TRUE(Contains(request.body, "usage=off_session"));
}

constexpr const char* kCardMethod = R"({"id":"pm_1","type":"card",
    "card":{"brand":"visa","last4":"4242","exp_month":12,"exp_year":2030}})";

TEST(StripeClientTest, CreateCardFromAConfirmedSetupIntentReadsTheSavedCard) {
    Fixture f;
    f.http->QueueResponse(200, R"({"id":"seti_1","status":"succeeded","customer":"cus_1","payment_method":"pm_1"})");
    f.http->QueueResponse(200, kCardMethod);

    Payments::CardResult card = f.client->CreateCard("idem-k", "seti_1", "cus_1");

    EXPECT_EQ(card.cardId, "pm_1");
    EXPECT_EQ(card.brand, "VISA");
    EXPECT_EQ(card.last4, "4242");
    EXPECT_EQ(card.expMonth, 12);
    EXPECT_EQ(card.expYear, 2030);
    ASSERT_EQ(f.http->GetRequestCount(), 2u);
    EXPECT_EQ(f.http->GetRequests()[0].url, "https://api.stripe.com/v1/setup_intents/seti_1");
    EXPECT_EQ(f.http->GetRequests()[1].url, "https://api.stripe.com/v1/payment_methods/pm_1");
}

TEST(StripeClientTest, CreateCardRefusesASetupIntentTheCustomerNeverConfirmed) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"seti_1","status":"requires_payment_method","customer":"cus_1"})");
    try {
        f.client->CreateCard("k", "seti_1", "cus_1");
        FAIL();
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "setup_not_complete");
    }
    EXPECT_EQ(f.http->GetRequestCount(), 1u);
}

TEST(StripeClientTest, CreateCardRefusesASetupIntentFromAnotherCustomer) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"seti_1","status":"succeeded","customer":"cus_OTHER","payment_method":"pm_1"})");
    try {
        f.client->CreateCard("k", "seti_1", "cus_1");
        FAIL();
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "customer_mismatch");
    }
}

TEST(StripeClientTest, CreateCardFromAPaymentMethodAttachesItFirst) {
    Fixture f;
    f.http->QueueResponse(200, kCardMethod);
    f.http->QueueResponse(200, kCardMethod);
    Payments::CardResult card = f.client->CreateCard("idem-a", "pm_1", "cus_1");
    EXPECT_EQ(card.cardId, "pm_1");
    ASSERT_EQ(f.http->GetRequestCount(), 2u);
    EXPECT_EQ(f.http->GetRequests()[0].url, "https://api.stripe.com/v1/payment_methods/pm_1/attach");
    EXPECT_EQ(f.http->GetRequests()[0].method, "POST");
    EXPECT_TRUE(Contains(f.http->GetRequests()[0].body, "customer=cus_1"));
}

TEST(StripeClientTest, CreateCardRefusesASourceThatIsNotStripes) {
    Fixture f;
    EXPECT_THROW(f.client->CreateCard("k", "cnon:square-nonce", "cus_1"), Payments::InvalidRequestException);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(StripeClientTest, CardBrandsAreNamedAsSquareNamesThem) {
    struct Case { const char* stripe; const char* ours; };
    for (const Case& c : {Case{"mastercard", "MASTERCARD"}, Case{"amex", "AMERICAN_EXPRESS"},
                          Case{"diners", "DISCOVER_DINERS"}, Case{"discover", "DISCOVER"}}) {
        Fixture f;
        f.http->QueueResponse(200, std::string(R"({"id":"pm_1","card":{"brand":")") + c.stripe +
            R"(","last4":"0005","exp_month":1,"exp_year":2031}})");
        f.http->QueueResponse(200, std::string(R"({"id":"pm_1","card":{"brand":")") + c.stripe +
            R"(","last4":"0005","exp_month":1,"exp_year":2031}})");
        EXPECT_EQ(f.client->CreateCard("k", "pm_1", "cus_1").brand, c.ours) << c.stripe;
    }
}

TEST(StripeClientTest, ListCardsReadsTheCustomersCardPaymentMethods) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"data":[
        {"id":"pm_1","card":{"brand":"visa","last4":"4242","exp_month":12,"exp_year":2030}},
        {"id":"pm_2","card":{"brand":"mastercard","last4":"4444","exp_month":6,"exp_year":2028}}]})");
    std::vector<Payments::CardInfo> cards = f.client->ListCards("cus_1");
    ASSERT_EQ(cards.size(), 2u);
    EXPECT_EQ(cards[0].cardId, "pm_1");
    EXPECT_EQ(cards[1].last4, "4444");
    EXPECT_TRUE(cards[1].enabled);
    EXPECT_TRUE(Contains(f.http->GetRequests()[0].url, "customer=cus_1"));
    EXPECT_TRUE(Contains(f.http->GetRequests()[0].url, "type=card"));
}

TEST(StripeClientTest, ListCardsOfACustomerWithNoneIsEmpty) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"data":[]})");
    EXPECT_TRUE(f.client->ListCards("cus_1").empty());
}

TEST(StripeClientTest, DisableCardDetachesThePaymentMethod) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"pm_1"})");
    f.client->DisableCard("pm_1");
    EXPECT_EQ(f.http->GetRequests()[0].url, "https://api.stripe.com/v1/payment_methods/pm_1/detach");
    EXPECT_EQ(f.http->GetRequests()[0].method, "POST");
}

// ---- Refunds -------------------------------------------------------------

TEST(StripeClientTest, RefundPaymentRefundsThePaymentIntent) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"re_1","status":"succeeded","amount":700,"currency":"usd"})");
    Payments::RefundResult refund =
        f.client->RefundPayment("pi_123", 700, "USD", "idem-r", "Class cancelled", RetryPolicy::NoRetry());
    EXPECT_EQ(refund.refundId, "re_1");
    EXPECT_EQ(refund.status, "COMPLETED");
    EXPECT_EQ(refund.amountCents, 700);
    EXPECT_EQ(refund.currency, "USD");
    const Http::HttpRequest& request = f.http->GetRequests()[0];
    EXPECT_EQ(request.url, "https://api.stripe.com/v1/refunds");
    EXPECT_TRUE(Contains(request.body, "payment_intent=pi_123"));
    EXPECT_TRUE(Contains(request.body, "amount=700"));
    EXPECT_TRUE(Contains(request.body, "metadata[reason]=Class%20cancelled"));
    EXPECT_EQ(request.headers.at("Idempotency-Key"), "idem-r");
}

TEST(StripeClientTest, APendingRefundIsPending) {
    Fixture f;
    f.http->SetNextResponse(200, R"({"id":"re_2","status":"pending","amount":100,"currency":"usd"})");
    EXPECT_EQ(f.client->RefundPayment("pi_1", 100, "USD", "k", "", RetryPolicy::NoRetry()).status, "PENDING");
}

TEST(StripeClientTest, ARefundOfMoreThanWasPaidIsAnInvalidRequest) {
    Fixture f;
    f.http->SetNextResponse(400, R"({"error":{"type":"invalid_request_error","code":"charge_already_refunded",
        "message":"Charge pi_1 has already been refunded."}})");
    EXPECT_THROW(f.client->RefundPayment("pi_1", 100, "USD", "k", "", RetryPolicy::NoRetry()),
        Payments::InvalidRequestException);
}

// ---- Test connection -----------------------------------------------------

TEST(StripeClientTest, TestConnectionReadsTheAccountAndChecksEachPermission) {
    Fixture f;
    f.http->SetResponseHandler([](const Http::HttpRequest& request) {
        Http::HttpResponse response;
        response.statusCode = 200;
        response.body = request.url.find("/account") != std::string::npos
            ? R"({"id":"acct_1","settings":{"dashboard":{"display_name":"Knotty Yoga"}}})"
            : R"({"data":[]})";
        return response;
    });

    Payments::ConnectionResult result = f.client->TestConnection();

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.accountName, "Knotty Yoga");
    EXPECT_TRUE(result.error.empty());
    ASSERT_EQ(result.permissions.size(), 5u);
    for (const Payments::PermissionCheck& permission : result.permissions) {
        EXPECT_TRUE(permission.granted) << permission.name;
    }
}

TEST(StripeClientTest, TestConnectionProbesTheWritesWithoutCreatingAnything) {
    Fixture f;
    f.http->SetResponseHandler([](const Http::HttpRequest& request) {
        Http::HttpResponse response;
        if (request.url.find("/account") != std::string::npos) {
            response.statusCode = 200;
            response.body = R"({"id":"acct_1"})";
        } else if (request.url.find("_permission_check") != std::string::npos) {
            response.statusCode = 404;
            response.body = R"({"error":{"type":"invalid_request_error","code":"resource_missing",
                "message":"No such object."}})";
        } else {
            response.statusCode = 400;
            response.body = R"({"error":{"type":"invalid_request_error","code":"parameter_missing",
                "message":"Missing required param."}})";
        }
        return response;
    });

    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_TRUE(result.ok);

    // Each permission is tried with a write, since a key may read what it
    // cannot write; and none of them can create anything: the ones with no
    // required field name an id that does not exist.
    std::set<std::string> posted;
    for (const Http::HttpRequest& request : f.http->GetRequests()) {
        if (request.url.find("/account") != std::string::npos) continue;
        EXPECT_EQ(request.method, "POST") << request.url;
        EXPECT_TRUE(request.body.empty()) << request.url;
        posted.insert(request.url.substr(request.url.find("/v1") + 3));
    }
    EXPECT_TRUE(posted.count("/customers/cus_permission_check"));
    EXPECT_TRUE(posted.count("/payment_intents"));
    EXPECT_TRUE(posted.count("/setup_intents/seti_permission_check/cancel"));
    EXPECT_TRUE(posted.count("/payment_methods/pm_permission_check/detach"));
    EXPECT_TRUE(posted.count("/refunds"));
    EXPECT_FALSE(posted.count("/customers"));
}

TEST(StripeClientTest, TestConnectionFailsAKeyThatCanReadButNotWrite) {
    Fixture f;
    f.http->SetResponseHandler([](const Http::HttpRequest& request) {
        Http::HttpResponse response;
        if (request.method == "GET") {
            // Read on everything: every GET answers.
            response.statusCode = 200;
            response.body = request.url.find("/account") != std::string::npos
                ? R"({"id":"acct_1"})" : R"({"data":[]})";
        } else {
            response.statusCode = 403;
            response.body = R"({"error":{"type":"invalid_request_error",
                "message":"The provided key 'rk_live_****' does not have the required permissions for this endpoint."}})";
        }
        return response;
    });

    Payments::ConnectionResult result = f.client->TestConnection();

    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(Contains(result.error, "required permissions"));
    ASSERT_EQ(result.permissions.size(), 5u);
    for (const Payments::PermissionCheck& permission : result.permissions) {
        EXPECT_FALSE(permission.granted) << permission.name;
    }
}

TEST(StripeClientTest, TestConnectionShowsStripesOwnErrorForAWrongKey) {
    Fixture f;
    f.http->SetNextResponse(401, R"({"error":{"type":"invalid_request_error",
        "message":"Invalid API Key provided: sk_test_****c123"}})");
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.error, "Invalid API Key provided: sk_test_****c123");
    EXPECT_TRUE(result.permissions.empty());
    // It stops at the first refusal rather than probing with a key Stripe rejects.
    EXPECT_EQ(f.http->GetRequestCount(), 1u);
}

TEST(StripeClientTest, TestConnectionListsWhichPermissionsARestrictedKeyLacks) {
    Fixture f;
    f.http->SetResponseHandler([](const Http::HttpRequest& request) {
        Http::HttpResponse response;
        if (request.url.find("/refunds") != std::string::npos ||
            request.url.find("/setup_intents") != std::string::npos) {
            response.statusCode = 403;
            response.body = R"({"error":{"type":"invalid_request_error",
                "message":"The provided key 'rk_test_****' does not have the required permissions for this endpoint."}})";
        } else {
            response.statusCode = request.url.find("/account") != std::string::npos ? 200 : 400;
            response.body = request.url.find("/account") != std::string::npos
                ? R"({"id":"acct_1","business_profile":{"name":"Knotty Yoga LLC"}})"
                : R"({"error":{"type":"invalid_request_error","code":"parameter_missing","message":"Missing."}})";
        }
        return response;
    });

    Payments::ConnectionResult result = f.client->TestConnection();

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.accountName, "Knotty Yoga LLC");
    EXPECT_TRUE(Contains(result.error, "required permissions"));
    ASSERT_EQ(result.permissions.size(), 5u);
    for (const Payments::PermissionCheck& permission : result.permissions) {
        const bool lacks = permission.name == "Refunds" || permission.name == "SetupIntents";
        EXPECT_EQ(permission.granted, !lacks) << permission.name;
    }
}

TEST(StripeClientTest, TestConnectionGoesOnWhenARestrictedKeyCannotReadTheAccount) {
    Fixture f;
    f.http->SetResponseHandler([](const Http::HttpRequest& request) {
        Http::HttpResponse response;
        if (request.url.find("/account") != std::string::npos) {
            response.statusCode = 403;
            response.body = R"({"error":{"type":"invalid_request_error",
                "message":"This key does not have the required permissions to read the account."}})";
        } else {
            response.statusCode = 400;
            response.body = R"({"error":{"type":"invalid_request_error","code":"parameter_missing","message":"Missing."}})";
        }
        return response;
    });
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_TRUE(result.ok);
    EXPECT_TRUE(result.accountName.empty());
    EXPECT_EQ(result.permissions.size(), 5u);
}

TEST(StripeClientTest, TestConnectionSaysWhenStripeCannotBeReached) {
    Fixture f;
    f.http->QueueError("could not resolve host");
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(Contains(result.error, "could not resolve host"));
}

}  // namespace
}  // namespace Stripe
