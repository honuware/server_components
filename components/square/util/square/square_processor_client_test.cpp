#include "square_processor_client.h"

#include <gtest/gtest.h>

#include "square_client_test_util.h"
#include "square_errors.h"
#include "util/http/http_client_test_util.h"

namespace {

using Payments::RetryPolicy;

struct Wrapped {
    Square::Test::TestSquareClientPtr square = Square::Test::MakeTestSquareClient();
    Payments::ProcessorClientPtr client;

    explicit Wrapped(std::string expectedLocationId = "")
        : client(Square::MakeSquareProcessorClient(square, std::move(expectedLocationId))) {}
};

TEST(SquareProcessorClientTest, IsTheSquareProcessor) {
    Wrapped wrapped;
    EXPECT_EQ(wrapped.client->GetProcessor(), Payments::Processor::Square);
}

TEST(SquareProcessorClientTest, PaymentPassesItsArgumentsThroughAndTheResultBack) {
    Wrapped wrapped;
    Square::PaymentResult queued;
    queued.paymentId = "pay_1";
    queued.status = "COMPLETED";
    queued.amountCents = 1500;
    queued.currency = "USD";
    wrapped.square->QueuePaymentResult(queued);

    Payments::PaymentResult result = wrapped.client->CreatePayment(
        "cnon:ok", 1500, "USD", "key-1", "A note", "cust_1", RetryPolicy::NoRetry(), false);

    EXPECT_EQ(result.paymentId, "pay_1");
    EXPECT_EQ(result.status, "COMPLETED");
    EXPECT_EQ(result.amountCents, 1500);
    EXPECT_EQ(result.currency, "USD");
    ASSERT_EQ(wrapped.square->GetCreatePaymentCalls().size(), 1u);
    const auto& call = wrapped.square->GetCreatePaymentCalls()[0];
    EXPECT_EQ(call.sourceId, "cnon:ok");
    EXPECT_EQ(call.idempotencyKey, "key-1");
    EXPECT_EQ(call.note, "A note");
    EXPECT_EQ(call.customerId, "cust_1");
    EXPECT_EQ(call.retryPolicy.maxRetries, 0);
}

TEST(SquareProcessorClientTest, ADeclinedCardIsTheProcessorNeutralDecline) {
    Wrapped wrapped;
    wrapped.square->QueuePaymentDeclined("CARD_DECLINED", "The card was declined");

    try {
        wrapped.client->CreatePayment(
            "cnon:bad", 1000, "USD", "key-2", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "CARD_DECLINED");
        EXPECT_EQ(e.GetDetail(), "The card was declined");
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Declined);
    }
}

TEST(SquareProcessorClientTest, EachSquareFailureBecomesItsNeutralKind) {
    Wrapped wrapped;

    wrapped.square->QueueInvalidRequest("BAD", "bad request", "amount");
    try {
        wrapped.client->CreatePayment("s", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL();
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetField(), "amount");
    }

    wrapped.square->QueueRateLimitError();
    EXPECT_THROW(
        wrapped.client->CreatePayment("s", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::RateLimitException);

    wrapped.square->QueueServerError("Square is down");
    EXPECT_THROW(
        wrapped.client->CreatePayment("s", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::ServerException);

    wrapped.square->QueueError(std::make_exception_ptr(
        Square::AuthenticationException("UNAUTHORIZED", "bad token")));
    EXPECT_THROW(
        wrapped.client->CreatePayment("s", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::AuthenticationException);

    wrapped.square->QueueError(std::make_exception_ptr(Square::NetworkException("unreachable")));
    EXPECT_THROW(
        wrapped.client->CreatePayment("s", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::NetworkException);
}

TEST(SquareProcessorClientTest, CustomerCardAndRefundCallsPassThrough) {
    Wrapped wrapped;

    Square::CustomerResult customer;
    customer.customerId = "cust_9";
    wrapped.square->QueueCustomerResult(customer);
    EXPECT_EQ(wrapped.client->CreateCustomer("k1", "a@example.com", "Ada", "L").customerId, "cust_9");
    EXPECT_EQ(wrapped.square->GetCreateCustomerCalls()[0].email, "a@example.com");

    Square::CreateCardResult card;
    card.cardId = "ccof:1";
    card.brand = "VISA";
    card.last4 = "1111";
    card.expMonth = 3;
    card.expYear = 2030;
    wrapped.square->QueueCreateCardResult(card);
    Payments::CardResult saved = wrapped.client->CreateCard("k2", "cnon:ok", "cust_9");
    EXPECT_EQ(saved.cardId, "ccof:1");
    EXPECT_EQ(saved.last4, "1111");
    EXPECT_EQ(saved.expYear, 2030);

    Square::RefundResult refund;
    refund.refundId = "ref_1";
    refund.status = "PENDING";
    refund.amountCents = 700;
    wrapped.square->QueueRefundResult(refund);
    Payments::RefundResult refunded =
        wrapped.client->RefundPayment("pay_1", 700, "USD", "k3", "late", RetryPolicy::NoRetry());
    EXPECT_EQ(refunded.refundId, "ref_1");
    EXPECT_EQ(wrapped.square->GetRefundPaymentCalls()[0].reason, "late");
}

TEST(SquareProcessorClientTest, ListAndDisableCardsPassThrough) {
    Wrapped wrapped;
    Square::CardInfo info;
    info.cardId = "ccof:1";
    info.last4 = "1111";
    info.enabled = true;
    wrapped.square->QueueCardInfoList({info});

    std::vector<Payments::CardInfo> cards = wrapped.client->ListCards("cust_9");
    ASSERT_EQ(cards.size(), 1u);
    EXPECT_EQ(cards[0].cardId, "ccof:1");
    EXPECT_TRUE(cards[0].enabled);

    wrapped.square->QueueDisableCardSuccess();
    wrapped.client->DisableCard("ccof:1");
    ASSERT_EQ(wrapped.square->GetDisableCardCalls().size(), 1u);
    EXPECT_EQ(wrapped.square->GetDisableCardCalls()[0].cardId, "ccof:1");
}

TEST(SquareProcessorClientTest, BeginCardSaveAsksSquareForNothing) {
    Wrapped wrapped;
    Payments::CardSetup setup = wrapped.client->BeginCardSave("k", "cust_9");
    EXPECT_TRUE(setup.setupId.empty());
    EXPECT_TRUE(setup.clientSecret.empty());
}

TEST(SquareProcessorClientTest, TestConnectionPassesWhenLocationsListed) {
    Wrapped wrapped;
    Square::LocationInfo location;
    location.locationId = "LOC1";
    location.name = "Main studio";
    wrapped.square->QueueLocations({location});

    Payments::ConnectionResult result = wrapped.client->TestConnection();
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.accountName, "Main studio");
    EXPECT_TRUE(result.error.empty());
}

TEST(SquareProcessorClientTest, TestConnectionShowsSquaresOwnErrorWhenRefused) {
    Wrapped wrapped;
    wrapped.square->QueueListLocationsError(std::make_exception_ptr(
        Square::AuthenticationException("UNAUTHORIZED", "This request could not be authorized.")));

    Payments::ConnectionResult result = wrapped.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.error, "This request could not be authorized.");
}

TEST(SquareProcessorClientTest, TestConnectionSaysWhenSquareCannotBeReached) {
    Wrapped wrapped;
    wrapped.square->QueueListLocationsError(
        std::make_exception_ptr(Square::NetworkException("timed out")));
    Payments::ConnectionResult result = wrapped.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("timed out"), std::string::npos);
}

// The connection is lost in the HTTP client, below the real SquareClient.
TEST(SquareProcessorClientTest, TestConnectionSaysWhenEveryTryLosesItsConnection) {
    auto http = Http::Test::MakeTestHttpClient();
    auto client = Square::MakeSquareProcessorClient(
        Square::MakeSquareClient(http, "token", /*sandbox=*/true));
    for (int i = 0; i < 4; ++i) http->QueueError("connection reset");

    Payments::ConnectionResult result = client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("Could not reach Square"), std::string::npos) << result.error;
    EXPECT_NE(result.error.find("connection reset"), std::string::npos) << result.error;
    EXPECT_EQ(http->GetRequestCount(), 4);
}

TEST(SquareProcessorClientTest, TestConnectionFailsWithNoLocations) {
    Wrapped wrapped;
    Payments::ConnectionResult result = wrapped.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
}

TEST(SquareProcessorClientTest, TestConnectionChecksTheConfiguredLocationIsOnTheAccount) {
    Square::LocationInfo main;
    main.locationId = "LOC1";
    main.name = "Main studio";
    Square::LocationInfo annex;
    annex.locationId = "LOC2";
    annex.name = "Annex";

    Wrapped matching("LOC2");
    matching.square->QueueLocations({main, annex});
    Payments::ConnectionResult found = matching.client->TestConnection();
    EXPECT_TRUE(found.ok);
    EXPECT_EQ(found.accountName, "Annex");

    Wrapped missing("LOC9");
    missing.square->QueueLocations({main, annex});
    Payments::ConnectionResult notFound = missing.client->TestConnection();
    EXPECT_FALSE(notFound.ok);
    EXPECT_NE(notFound.error.find("LOC9"), std::string::npos);
}

TEST(SquareProcessorClientTest, WorksOverTheRealSquareClientToo) {
    auto http = Http::Test::MakeTestHttpClient();
    auto square = Square::MakeSquareClient(http, "token", /*sandbox=*/true);
    auto client = Square::MakeSquareProcessorClient(square);

    http->SetNextResponse(402, R"({
        "errors": [{
            "category": "PAYMENT_METHOD_ERROR",
            "code": "CARD_DECLINED",
            "detail": "Card declined."
        }]
    })");
    EXPECT_THROW(
        client->CreatePayment("cnon:x", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
        Payments::PaymentDeclinedException);
}

// What an app reads to know a charge may have gone through.
TEST(SquareProcessorClientTest, AChargeNobodyAnsweredThenRateLimitedIsANetworkError) {
    auto http = Http::Test::MakeTestHttpClient();
    auto client = Square::MakeSquareProcessorClient(
        Square::MakeSquareClient(http, "token", /*sandbox=*/true));
    http->QueueError("connection reset");
    http->QueueResponse(429, R"({"errors":[{"category":"RATE_LIMIT_ERROR"}]})");

    RetryPolicy once = RetryPolicy::NoRetry();
    once.maxRetries = 1;
    EXPECT_THROW(
        client->CreatePayment("cnon:x", 100, "USD", "k", "", "", once, false),
        Payments::NetworkException);
}

}  // namespace
