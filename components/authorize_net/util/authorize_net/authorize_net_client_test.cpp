#include "authorize_net_client.h"

#include <gtest/gtest.h>

#include <deque>
#include <stdexcept>
#include <string>
#include <vector>

#include "util/http/http_client_test_util.h"
#include "util/json_value.h"

namespace AuthorizeNet {
namespace {

using Payments::RetryPolicy;

constexpr const char* kAuth = R"("merchantAuthentication":{"name":"LOGINID","transactionKey":"TXKEY"})";

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

// Authorize.Net's answers are HTTP 200 with a byte-order mark in front.
struct Fixture {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    Payments::ProcessorClientPtr client;

    explicit Fixture(Payments::Mode mode = Payments::Mode::Test) {
        client = MakeAuthorizeNetClient(http, "LOGINID", "TXKEY", mode);
    }

    void Answer(const std::string& json, int status = 200, bool withBom = true) {
        http->QueueResponse(status, (withBom ? "\xEF\xBB\xBF" : "") + json);
    }

    const Http::HttpRequest& Request(size_t index = 0) const { return http->GetRequests().at(index); }
};

const std::string kOk = R"("messages":{"resultCode":"Ok","message":[{"code":"I00001","text":"Successful."}]})";

std::string Approved(const std::string& transId = "2149186848", const std::string& code = "1") {
    return R"({"transactionResponse":{"responseCode":")" + code + R"(","authCode":"HW1","transId":")" + transId +
        R"(","messages":[{"code":"1","description":"This transaction has been approved."}]},)" + kOk + "}";
}

std::string Declined(const std::string& responseCode = "2", const std::string& errorCode = "2",
                     const std::string& text = "This transaction has been declined.") {
    return R"({"transactionResponse":{"responseCode":")" + responseCode + R"(","transId":"0","errors":[{"errorCode":")" +
        errorCode + R"(","errorText":")" + text +
        R"("}]},"messages":{"resultCode":"Error","message":[{"code":"E00027","text":"The transaction was unsuccessful."}]}})";
}

std::string ApiError(const std::string& code, const std::string& text) {
    return R"({"messages":{"resultCode":"Error","message":[{"code":")" + code + R"(","text":")" + text + R"("}]}})";
}

// ---- Payments -------------------------------------------------------------

TEST(AuthorizeNetClientTest, IsTheAuthorizeNetProcessor) {
    Fixture f;
    EXPECT_EQ(f.client->GetProcessor(), Payments::Processor::AuthorizeNet);
}

TEST(AuthorizeNetClientTest, ACheckoutChargesTheNonceInTheOrderTheSchemaWants) {
    Fixture f;
    f.Answer(Approved());
    Payments::PaymentResult result = f.client->CreatePayment(
        "NONCE1", 2500, "USD", "idem-1", "Drop-in", "", RetryPolicy::NoRetry(), false);

    EXPECT_EQ(result.paymentId, "2149186848");
    EXPECT_EQ(result.status, "COMPLETED");
    EXPECT_EQ(result.amountCents, 2500);
    EXPECT_EQ(result.currency, "USD");

    ASSERT_EQ(f.http->GetRequestCount(), 1u);
    const Http::HttpRequest& request = f.Request();
    EXPECT_EQ(request.url, "https://apitest.authorize.net/xml/v1/request.api");
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.headers.at("Content-Type"), "application/json");
    EXPECT_GT(request.timeoutMilliseconds, 0);
    EXPECT_GT(request.connectTimeoutMilliseconds, 0);
    // Exactly this, in this order: Authorize.Net refuses elements out of order.
    EXPECT_EQ(
        request.body,
        std::string(R"({"createTransactionRequest":{)") + kAuth +
        R"(,"transactionRequest":{"transactionType":"authCaptureTransaction","amount":"25.00",)"
        R"("payment":{"opaqueData":{"dataDescriptor":"COMMON.ACCEPT.INAPP.PAYMENT","dataValue":"NONCE1"}},)"
        R"("order":{"description":"Drop-in"}}}})");
}

TEST(AuthorizeNetClientTest, ALiveStudioTalksToTheLiveAddress) {
    Fixture f(Payments::Mode::Live);
    f.Answer(Approved());
    f.client->CreatePayment("NONCE1", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
    EXPECT_EQ(f.Request().url, "https://api.authorize.net/xml/v1/request.api");
    EXPECT_EQ(AuthorizeNetUrl(Payments::Mode::Test), "https://apitest.authorize.net/xml/v1/request.api");
}

TEST(AuthorizeNetClientTest, ARenewalChargesTheSavedPaymentProfile) {
    Fixture f;
    f.Answer(Approved("777"));
    Payments::PaymentResult result = f.client->CreatePayment(
        "PROFILE9:PAY4", 1999, "USD", "idem-2", "", "PROFILE9", RetryPolicy::NoRetry(), true);
    EXPECT_EQ(result.paymentId, "777");
    EXPECT_EQ(
        f.Request().body,
        std::string(R"({"createTransactionRequest":{)") + kAuth +
        R"(,"transactionRequest":{"transactionType":"authCaptureTransaction","amount":"19.99",)"
        R"("profile":{"customerProfileId":"PROFILE9","paymentProfile":{"paymentProfileId":"PAY4"}}}}})");
}

TEST(AuthorizeNetClientTest, ABarePaymentProfileIdIsChargedUnderTheCustomer) {
    Fixture f;
    f.Answer(Approved());
    f.client->CreatePayment("PAY4", 500, "USD", "k", "", "PROFILE9", RetryPolicy::NoRetry(), true);
    EXPECT_TRUE(Contains(f.Request().body, R"("profile":{"customerProfileId":"PROFILE9","paymentProfile":{"paymentProfileId":"PAY4"}})"));
}

TEST(AuthorizeNetClientTest, ACardOfAnotherCustomerIsNotCharged) {
    Fixture f;
    EXPECT_THROW(
        f.client->CreatePayment("OTHER:PAY4", 500, "USD", "k", "", "PROFILE9", RetryPolicy::NoRetry(), true),
        Payments::InvalidRequestException);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(AuthorizeNetClientTest, AnEmptySourceIsRefusedBeforeAnythingIsSent) {
    Fixture f;
    EXPECT_THROW(f.client->CreatePayment("", 500, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
                 Payments::InvalidRequestException);
    EXPECT_THROW(f.client->CreatePayment("", 500, "USD", "k", "", "PROFILE9", RetryPolicy::NoRetry(), true),
                 Payments::InvalidRequestException);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(AuthorizeNetClientTest, ADeclinedChargeIsAPaymentDeclinedException) {
    Fixture f;
    f.Answer(Declined());
    try {
        f.client->CreatePayment("NONCE1", 2500, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "2");
        EXPECT_EQ(e.GetDetail(), "This transaction has been declined.");
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Declined);
    }
}

TEST(AuthorizeNetClientTest, AnExpiredOrInvalidCardIsADeclineToo) {
    for (const char* code : {"6", "8"}) {
        Fixture f;
        f.Answer(Declined("3", code, "The credit card has expired."));
        EXPECT_THROW(f.client->CreatePayment("N", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
                     Payments::PaymentDeclinedException) << code;
    }
}

TEST(AuthorizeNetClientTest, ADuplicateIsOurRequestBeingWrongNotTheCard) {
    Fixture f;
    f.Answer(Declined("3", "11", "A duplicate transaction has been submitted."));
    try {
        f.client->CreatePayment("N", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "11");
    }
}

TEST(AuthorizeNetClientTest, AHeldTransactionIsPending) {
    Fixture f;
    f.Answer(Approved("888", "4"));
    EXPECT_EQ(f.client->CreatePayment("N", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false).status, "PENDING");
}

TEST(AuthorizeNetClientTest, APaymentIsSentOnceWhateverTheRetryPolicySays) {
    Fixture f;
    f.http->QueueError("connection reset");
    RetryPolicy generous;
    generous.maxRetries = 5;
    EXPECT_THROW(f.client->CreatePayment("N", 100, "USD", "k", "", "", generous, false), Payments::NetworkException);
    EXPECT_EQ(f.http->GetRequestCount(), 1u);

    Fixture g;
    g.Answer("", 502, false);
    EXPECT_THROW(g.client->CreatePayment("N", 100, "USD", "k", "", "", generous, false), Payments::ServerException);
    EXPECT_EQ(g.http->GetRequestCount(), 1u);
}

TEST(AuthorizeNetClientTest, TheNoteIsCutToWhatAuthorizeNetTakes) {
    Fixture f;
    f.Answer(Approved());
    f.client->CreatePayment("N", 100, "USD", "k", std::string(400, 'x'), "", RetryPolicy::NoRetry(), false);
    Json::Value body = Json::Value::FromText(f.Request().body);
    const std::string description = body["createTransactionRequest"]["transactionRequest"]["order"]["description"].Get<std::string>();
    EXPECT_EQ(description.size(), 255u);
}

TEST(AuthorizeNetClientTest, WrongKeysAreAnAuthenticationException) {
    Fixture f;
    f.Answer(ApiError("E00007", "User authentication failed due to invalid authentication values."));
    try {
        f.client->CreatePayment("N", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false);
        FAIL() << "expected an authentication failure";
    } catch (const Payments::AuthenticationException& e) {
        EXPECT_EQ(e.GetCode(), "E00007");
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Authentication);
    }
}

TEST(AuthorizeNetClientTest, AnAnswerThatCannotBeReadIsAServerException) {
    Fixture f;
    f.Answer("<html>Bad gateway</html>", 200, false);
    EXPECT_THROW(f.client->CreatePayment("N", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false),
                 Payments::ServerException);
}

TEST(AuthorizeNetClientTest, TheByteOrderMarkInFrontOfAnAnswerIsIgnored) {
    Fixture f;
    f.Answer(Approved(), 200, /*withBom=*/false);
    EXPECT_EQ(f.client->CreatePayment("N", 100, "USD", "k", "", "", RetryPolicy::NoRetry(), false).status, "COMPLETED");
}

// ---- Customers and saved cards ---------------------------------------------

TEST(AuthorizeNetClientTest, CreateCustomerMakesAProfileWithIdsThatBelongToTheKey) {
    Fixture f;
    f.Answer(R"({"customerProfileId":"1234567","customerPaymentProfileIdList":[],)" + kOk + "}");
    Payments::CustomerResult customer = f.client->CreateCustomer("idem-3", "a@example.test", "Ada", "Lovelace");
    EXPECT_EQ(customer.customerId, "1234567");

    const Http::HttpRequest& request = f.Request();
    Json::Value body = Json::Value::FromText(request.body);
    Json::Value profile = body["createCustomerProfileRequest"]["profile"];
    EXPECT_LE(profile["merchantCustomerId"].Get<std::string>().size(), 20u);
    EXPECT_TRUE(Contains(profile["description"].Get<std::string>(), "Ada Lovelace ("));
    // The email isn't sent: two people who share one stay two profiles.
    EXPECT_FALSE(Contains(request.body, "a@example.test"));
    EXPECT_FALSE(profile.HasChild("email"));
    EXPECT_TRUE(Contains(request.body, std::string(R"({"createCustomerProfileRequest":{)") + kAuth + R"(,"profile":{"merchantCustomerId":")"));

    // Another key, another profile id.
    f.Answer(R"({"customerProfileId":"1234568",)" + kOk + "}");
    f.client->CreateCustomer("idem-4", "a@example.test", "Ada", "Lovelace");
    Json::Value second = Json::Value::FromText(f.Request(1).body);
    EXPECT_NE(second["createCustomerProfileRequest"]["profile"]["merchantCustomerId"].Get<std::string>(),
              profile["merchantCustomerId"].Get<std::string>());
}

TEST(AuthorizeNetClientTest, AskingForTheSameCustomerAgainAnswersTheProfileAlreadyMade) {
    Fixture f;
    f.Answer(ApiError("E00039", "A duplicate record with ID 1234567 already exists."));
    Payments::CustomerResult customer = f.client->CreateCustomer("idem-3", "", "Ada", "");
    EXPECT_EQ(customer.customerId, "1234567");
}

TEST(AuthorizeNetClientTest, GetCustomerReadsTheProfile) {
    Fixture f;
    f.Answer(R"({"profile":{"customerProfileId":"1234567","paymentProfiles":[]},)" + kOk + "}");
    EXPECT_EQ(f.client->GetCustomer("1234567").customerId, "1234567");
    EXPECT_EQ(f.Request().body, std::string(R"({"getCustomerProfileRequest":{)") + kAuth + R"(,"customerProfileId":"1234567"}})");
}

TEST(AuthorizeNetClientTest, BeginCardSaveHasNothingForTheBrowser) {
    Fixture f;
    Payments::CardSetup setup = f.client->BeginCardSave("k", "1234567");
    EXPECT_TRUE(setup.setupId.empty());
    EXPECT_TRUE(setup.clientSecret.empty());
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(AuthorizeNetClientTest, CreateCardSavesTheNonceAndReadsTheCardBack) {
    Fixture f;
    f.Answer(R"({"customerPaymentProfileId":"9876543","validationDirectResponse":"1,1,1,This transaction has been approved.",)" + kOk + "}");
    f.Answer(R"({"paymentProfile":{"customerProfileId":"1234567","customerPaymentProfileId":"9876543",
        "payment":{"creditCard":{"cardNumber":"XXXX1111","expirationDate":"2029-04","cardType":"Visa"}}},)" + kOk + "}");

    Payments::CardResult card = f.client->CreateCard("idem-5", "NONCE2", "1234567");

    EXPECT_EQ(card.cardId, "1234567:9876543");
    EXPECT_EQ(card.brand, "VISA");
    EXPECT_EQ(card.last4, "1111");
    EXPECT_EQ(card.expMonth, 4);
    EXPECT_EQ(card.expYear, 2029);
    ASSERT_EQ(f.http->GetRequestCount(), 2u);
    EXPECT_EQ(
        f.Request(0).body,
        std::string(R"({"createCustomerPaymentProfileRequest":{)") + kAuth +
        R"(,"customerProfileId":"1234567","paymentProfile":{"payment":{"opaqueData":)"
        R"({"dataDescriptor":"COMMON.ACCEPT.INAPP.PAYMENT","dataValue":"NONCE2"}}},"validationMode":"liveMode"}})");
    EXPECT_EQ(
        f.Request(1).body,
        std::string(R"({"getCustomerPaymentProfileRequest":{)") + kAuth +
        R"(,"customerProfileId":"1234567","customerPaymentProfileId":"9876543","unmaskExpirationDate":"true"}})");
}

TEST(AuthorizeNetClientTest, TheSameCardSavedTwiceAnswersTheProfileThatHoldsIt) {
    Fixture f;
    // Authorize.Net words a duplicate payment profile without the id, and gives
    // the id in the body.
    f.Answer(R"({"customerPaymentProfileId":"9876543","messages":{"resultCode":"Error","message":[{"code":"E00039","text":"A duplicate customer payment profile already exists."}]}})");
    f.Answer(R"({"paymentProfile":{"customerPaymentProfileId":"9876543",
        "payment":{"creditCard":{"cardNumber":"XXXX1111","expirationDate":"2029-04","cardType":"MasterCard"}}},)" + kOk + "}");
    EXPECT_EQ(f.client->CreateCard("k", "NONCE2", "1234567").cardId, "1234567:9876543");
}

TEST(AuthorizeNetClientTest, ACardTheBankRefusesWhenSavedIsADeclineWithTheBanksReason) {
    Fixture f;
    f.Answer(R"({"validationDirectResponse":"3,1,8,The credit card has expired.,","messages":{"resultCode":"Error","message":[{"code":"E00027","text":"The transaction was unsuccessful."}]}})");
    try {
        f.client->CreateCard("k", "NONCE2", "1234567");
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetDetail(), "The credit card has expired.");
    }
}

TEST(AuthorizeNetClientTest, CreateCardNeedsACustomerAndANonce) {
    Fixture f;
    EXPECT_THROW(f.client->CreateCard("k", "NONCE2", ""), Payments::InvalidRequestException);
    EXPECT_THROW(f.client->CreateCard("k", "", "1234567"), Payments::InvalidRequestException);
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

TEST(AuthorizeNetClientTest, ListCardsReadsTheProfilesCards) {
    Fixture f;
    f.Answer(R"({"profile":{"customerProfileId":"1234567","paymentProfiles":[
        {"customerPaymentProfileId":"11","payment":{"creditCard":{"cardNumber":"XXXX4242","expirationDate":"2030-12","cardType":"Visa"}}},
        {"customerPaymentProfileId":"12","payment":{"bankAccount":{"accountNumber":"XXXX0001"}}},
        {"customerPaymentProfileId":"13","payment":{"creditCard":{"cardNumber":"XXXX0005","expirationDate":"XXXX","cardType":"AmericanExpress"}}}
    ]},)" + kOk + "}");
    std::vector<Payments::CardInfo> cards = f.client->ListCards("1234567");

    // The bank account isn't a card.
    ASSERT_EQ(cards.size(), 2u);
    EXPECT_EQ(cards[0].cardId, "1234567:11");
    EXPECT_EQ(cards[0].brand, "VISA");
    EXPECT_EQ(cards[0].last4, "4242");
    EXPECT_EQ(cards[0].expMonth, 12);
    EXPECT_EQ(cards[0].expYear, 2030);
    EXPECT_TRUE(cards[0].enabled);
    EXPECT_EQ(cards[1].brand, "AMERICAN_EXPRESS");
    // A masked expiry is no date, not a wrong one.
    EXPECT_EQ(cards[1].expYear, 0);
    EXPECT_EQ(
        f.Request().body,
        std::string(R"({"getCustomerProfileRequest":{)") + kAuth + R"(,"customerProfileId":"1234567","unmaskExpirationDate":"true"}})");
}

TEST(AuthorizeNetClientTest, AProfileWithOneCardSentAsAnObjectIsStillRead) {
    Fixture f;
    f.Answer(R"({"profile":{"paymentProfiles":{"customerPaymentProfileId":"11","payment":{"creditCard":{"cardNumber":"XXXX4242","cardType":"Visa"}}}},)" + kOk + "}");
    EXPECT_EQ(f.client->ListCards("1234567").size(), 1u);
}

TEST(AuthorizeNetClientTest, AProfileWithNoCardsListsNone) {
    Fixture f;
    f.Answer(R"({"profile":{"customerProfileId":"1234567"},)" + kOk + "}");
    EXPECT_TRUE(f.client->ListCards("1234567").empty());
}

TEST(AuthorizeNetClientTest, AReadIsRetriedAfterAServerError) {
    Fixture f;
    f.Answer("", 503, false);
    f.Answer(R"({"profile":{"customerProfileId":"1234567"},)" + kOk + "}");
    EXPECT_NO_THROW(f.client->ListCards("1234567"));
    EXPECT_EQ(f.http->GetRequestCount(), 2u);
}

TEST(AuthorizeNetClientTest, DisableCardDeletesThePaymentProfileUnderItsCustomer) {
    Fixture f;
    f.Answer(std::string("{") + kOk + "}");
    f.client->DisableCard("1234567:9876543");
    EXPECT_EQ(
        f.Request().body,
        std::string(R"({"deleteCustomerPaymentProfileRequest":{)") + kAuth +
        R"(,"customerProfileId":"1234567","customerPaymentProfileId":"9876543"}})");
}

TEST(AuthorizeNetClientTest, DisableCardRefusesAnIdWithoutBothHalves) {
    Fixture f;
    for (const char* bad : {"9876543", ":9876543", "1234567:", ""}) {
        EXPECT_THROW(f.client->DisableCard(bad), Payments::InvalidRequestException) << bad;
    }
    EXPECT_EQ(f.http->GetRequestCount(), 0u);
}

// ---- Refunds --------------------------------------------------------------

std::string Details(const std::string& status, const std::string& settleAmount = "25.00") {
    return R"({"transaction":{"transId":"2149186848","transactionType":"authCaptureTransaction","transactionStatus":")" +
        status + R"(","authAmount":25.00,"settleAmount":)" + settleAmount +
        R"(,"payment":{"creditCard":{"cardNumber":"XXXX1111","expirationDate":"XXXX","cardType":"Visa"}}},)" + kOk + "}";
}

TEST(AuthorizeNetClientTest, APaymentThatHasNotSettledIsVoided) {
    Fixture f;
    f.Answer(Details("capturedPendingSettlement"));
    f.Answer(Approved("2149186999"));
    Payments::RefundResult refund = f.client->RefundPayment("2149186848", 2500, "USD", "k", "Cancelled", RetryPolicy::NoRetry());

    EXPECT_EQ(refund.refundId, "2149186999");
    EXPECT_EQ(refund.status, "COMPLETED");
    EXPECT_EQ(refund.amountCents, 2500);
    ASSERT_EQ(f.http->GetRequestCount(), 2u);
    EXPECT_EQ(f.Request(0).body, std::string(R"({"getTransactionDetailsRequest":{)") + kAuth + R"(,"transId":"2149186848"}})");
    EXPECT_EQ(
        f.Request(1).body,
        std::string(R"({"createTransactionRequest":{)") + kAuth +
        R"(,"transactionRequest":{"transactionType":"voidTransaction","refTransId":"2149186848"}}})");
}

TEST(AuthorizeNetClientTest, PartOfAPaymentThatHasNotSettledCannotBeRefundedYet) {
    Fixture f;
    f.Answer(Details("capturedPendingSettlement"));
    try {
        f.client->RefundPayment("2149186848", 1000, "USD", "k", "", RetryPolicy::NoRetry());
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "partial_refund_before_settlement");
    }
    // Nothing was voided or refunded.
    EXPECT_EQ(f.http->GetRequestCount(), 1u);
}

TEST(AuthorizeNetClientTest, ASettledPaymentIsRefundedByItsLastFourDigits) {
    Fixture f;
    f.Answer(Details("settledSuccessfully"));
    f.Answer(Approved("2149187000"));
    Payments::RefundResult refund = f.client->RefundPayment("2149186848", 1000, "USD", "k", "", RetryPolicy::NoRetry());

    EXPECT_EQ(refund.refundId, "2149187000");
    EXPECT_EQ(refund.amountCents, 1000);
    EXPECT_EQ(
        f.Request(1).body,
        std::string(R"({"createTransactionRequest":{)") + kAuth +
        R"(,"transactionRequest":{"transactionType":"refundTransaction","amount":"10.00",)"
        R"("payment":{"creditCard":{"cardNumber":"1111","expirationDate":"XXXX"}},"refTransId":"2149186848"}}})");
}

TEST(AuthorizeNetClientTest, ASettledPaymentCanBeRefundedInFull) {
    Fixture f;
    f.Answer(Details("settledSuccessfully"));
    f.Answer(Approved("2149187001"));
    EXPECT_NO_THROW(f.client->RefundPayment("2149186848", 2500, "USD", "k", "", RetryPolicy::NoRetry()));
}

TEST(AuthorizeNetClientTest, APaymentAlreadyVoidedOrDeclinedIsNotRefundable) {
    for (const char* status : {"voided", "declined", "refundSettledSuccessfully", "generalError"}) {
        Fixture f;
        f.Answer(Details(status));
        try {
            f.client->RefundPayment("2149186848", 2500, "USD", "k", "", RetryPolicy::NoRetry());
            FAIL() << "expected a refusal for " << status;
        } catch (const Payments::InvalidRequestException& e) {
            EXPECT_EQ(e.GetCode(), "not_refundable") << status;
        }
        EXPECT_EQ(f.http->GetRequestCount(), 1u) << status;
    }
}

TEST(AuthorizeNetClientTest, APaymentAuthorizeNetDoesNotKnowIsNotFound) {
    Fixture f;
    f.Answer(ApiError("E00040", "The record cannot be found."));
    EXPECT_THROW(f.client->RefundPayment("1", 100, "USD", "k", "", RetryPolicy::NoRetry()), Payments::InvalidRequestException);
}

TEST(AuthorizeNetClientTest, ARefundAuthorizeNetRefusesIsReported) {
    Fixture f;
    f.Answer(Details("settledSuccessfully"));
    f.Answer(Declined("3", "54", "The referenced transaction does not meet the criteria for issuing a credit."));
    try {
        f.client->RefundPayment("2149186848", 2500, "USD", "k", "", RetryPolicy::NoRetry());
        FAIL() << "expected a refusal";
    } catch (const Payments::InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "54");
    }
}

TEST(AuthorizeNetClientTest, ARefundIsSentOnce) {
    Fixture f;
    f.Answer(Details("settledSuccessfully"));
    f.http->QueueError("connection reset");
    EXPECT_THROW(f.client->RefundPayment("2149186848", 2500, "USD", "k", "", RetryPolicy::Default()), Payments::NetworkException);
    EXPECT_EQ(f.http->GetRequestCount(), 2u);
}

// ---- Test connection -------------------------------------------------------

TEST(AuthorizeNetClientTest, TestConnectionRunsTheAuthenticationCall) {
    Fixture f;
    f.Answer(std::string("{") + kOk + "}");
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_TRUE(result.ok);
    EXPECT_TRUE(result.error.empty());
    EXPECT_EQ(f.Request().body, std::string(R"({"authenticateTestRequest":{)") + kAuth + "}}");
}

TEST(AuthorizeNetClientTest, TestConnectionShowsAuthorizeNetsOwnWordsWhenTheKeysAreRefused) {
    Fixture f;
    f.Answer(ApiError("E00007", "User authentication failed due to invalid authentication values."));
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.error, "User authentication failed due to invalid authentication values.");
}

TEST(AuthorizeNetClientTest, TestConnectionDoesNotThrowWhenAuthorizeNetCannotBeReached) {
    Fixture f;
    f.http->QueueError("could not resolve host");
    Payments::ConnectionResult result = f.client->TestConnection();
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(Contains(result.error, "Could not reach Authorize.Net"));
}

TEST(AuthorizeNetClientTest, AKeyWithAQuoteInItCannotChangeTheRequest) {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    http->QueueResponse(200, std::string("{") + kOk + "}");
    Payments::ProcessorClientPtr client = MakeAuthorizeNetClient(http, R"(a","x":"b)", "TXKEY", Payments::Mode::Test);
    client->TestConnection();
    Json::Value body = Json::Value::FromText(http->GetRequests()[0].body);
    EXPECT_EQ(body["authenticateTestRequest"]["merchantAuthentication"]["name"].Get<std::string>(), R"(a","x":"b)");
}

}  // namespace
}  // namespace AuthorizeNet
