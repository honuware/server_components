#include "authorize_net_client_test_util.h"

#include <gtest/gtest.h>

namespace AuthorizeNet {
namespace Test {
namespace {

TEST(AuthorizeNetTestClientTest, ReportsItselfAsAuthorizeNet) {
    EXPECT_EQ(MakeTestAuthorizeNetClient()->GetProcessor(), Payments::Processor::AuthorizeNet);
}

TEST(AuthorizeNetTestClientTest, ADeclineIsAPaymentDeclinedException) {
    TestAuthorizeNetClient client;
    client.QueueCardDeclined();
    try {
        client.CreatePayment("nonce", 100, "USD", "k", "", "", Payments::RetryPolicy::Default(), false);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "2");
        EXPECT_EQ(e.GetDetail(), "This transaction has been declined.");
    }
}

TEST(AuthorizeNetTestClientTest, ASavedCardsIdCarriesItsCustomerProfile) {
    TestAuthorizeNetClient client;
    Payments::CardResult card = client.CreateCard("k", "nonce", "50000");
    EXPECT_NE(card.cardId.find(':'), std::string::npos);
}

TEST(AuthorizeNetTestClientTest, ASavedCardsIdNamesTheCustomerTheDoubleMade) {
    TestAuthorizeNetClient client;
    const std::string customerId =
        client.CreateCustomer("k1", "ada@example.test", "Ada", "Lovelace").customerId;
    Payments::CardResult card = client.CreateCard("k2", "nonce", customerId);
    // What the real client's ResolveSavedCard splits and checks against the customer.
    EXPECT_EQ(card.cardId.substr(0, card.cardId.find(':')), customerId);
    EXPECT_NE(card.cardId.find(':'), std::string::npos);
}

TEST(AuthorizeNetTestClientTest, NamesTheSandboxDeclineZip) {
    EXPECT_STREQ(TestAuthorizeNetClient::kDeclinedZip, "46282");
}

}  // namespace
}  // namespace Test
}  // namespace AuthorizeNet
