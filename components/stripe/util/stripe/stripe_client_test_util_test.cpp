#include "stripe_client_test_util.h"

#include <gtest/gtest.h>

namespace Stripe {
namespace Test {
namespace {

TEST(TestStripeClientTest, ReportsItselfAsStripe) {
    EXPECT_EQ(MakeTestStripeClient()->GetProcessor(), Payments::Processor::Stripe);
}

TEST(TestStripeClientTest, MakesUpIdsShapedLikeStripes) {
    TestStripeClient client;
    EXPECT_EQ(client.CreatePayment("pm_1", 100, "USD", "k", "", "", Payments::RetryPolicy::NoRetry(), true)
                  .paymentId.rfind("pi_", 0), 0u);
    EXPECT_EQ(client.CreateCustomer("k", "a@example.com", "A", "B").customerId.rfind("cus_", 0), 0u);
    EXPECT_EQ(client.BeginCardSave("k", "cus_1").setupId.rfind("seti_", 0), 0u);
    EXPECT_EQ(client.CreateCard("k", "seti_1", "cus_1").cardId.rfind("pm_", 0), 0u);
    EXPECT_EQ(client.RefundPayment("pi_1", 100, "USD", "k", "", Payments::RetryPolicy::NoRetry())
                  .refundId.rfind("re_", 0), 0u);
}

TEST(TestStripeClientTest, ADeclinedCardIsTheProcessorNeutralDecline) {
    TestStripeClient client;
    client.QueueCardDeclined("insufficient_funds", "Your card has insufficient funds.");
    try {
        client.CreatePayment("pm_1", 100, "USD", "k", "", "cus_1", Payments::RetryPolicy::NoRetry(), true);
        FAIL() << "expected a decline";
    } catch (const Payments::PaymentDeclinedException& e) {
        EXPECT_EQ(e.GetCode(), "insufficient_funds");
        EXPECT_EQ(Payments::ClassifyError(e), Payments::ErrorKind::Declined);
    }
}

TEST(TestStripeClientTest, TheDocumentedTestCardForADeclinedRenewalIsNamed) {
    EXPECT_STREQ(TestStripeClient::kDeclinedAfterAttachCard, "4000000000000341");
}

}  // namespace
}  // namespace Test
}  // namespace Stripe
