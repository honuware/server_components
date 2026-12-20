#include "authorize_net_client_test_util.h"

#include <gtest/gtest.h>

namespace AuthorizeNet {
namespace Test {
namespace {

TEST(TestAuthorizeNetClientTest, ReportsItselfAsAuthorizeNet) {
    EXPECT_EQ(MakeTestAuthorizeNetClient()->GetProcessor(), Payments::Processor::AuthorizeNet);
}

TEST(TestAuthorizeNetClientTest, ADeclineIsAPaymentDeclinedException) {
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

TEST(TestAuthorizeNetClientTest, ASavedCardsIdCarriesItsCustomerProfile) {
    TestAuthorizeNetClient client;
    Payments::CardResult card = client.CreateCard("k", "nonce", "50000");
    EXPECT_NE(card.cardId.find(':'), std::string::npos);
}

TEST(TestAuthorizeNetClientTest, NamesTheSandboxDeclineZip) {
    EXPECT_STREQ(TestAuthorizeNetClient::kDeclinedZip, "46282");
}

}  // namespace
}  // namespace Test
}  // namespace AuthorizeNet
