#include "processor_client_test_util.h"

#include <gtest/gtest.h>

namespace Payments {
namespace Test {
namespace {

TEST(TestProcessorClientTest, PaymentRecordsItsArgumentsAndSucceedsByDefault) {
    TestProcessorClient client(Processor::Stripe);
    PaymentResult result = client.CreatePayment(
        "pm_1", 2500, "USD", "key-1", "Drop-in", "cus_1", RetryPolicy::NoRetry(), true);

    EXPECT_EQ(result.status, "COMPLETED");
    EXPECT_EQ(result.amountCents, 2500);
    EXPECT_EQ(result.currency, "USD");
    ASSERT_EQ(client.GetCreatePaymentCalls().size(), 1u);
    const CreatePaymentArgs& call = client.GetCreatePaymentCalls()[0];
    EXPECT_EQ(call.sourceId, "pm_1");
    EXPECT_EQ(call.customerId, "cus_1");
    EXPECT_EQ(call.idempotencyKey, "key-1");
    EXPECT_TRUE(call.offSession);
}

TEST(TestProcessorClientTest, ReportsTheProcessorItStandsFor) {
    EXPECT_EQ(MakeTestProcessorClient(Processor::Square)->GetProcessor(), Processor::Square);
    EXPECT_EQ(MakeTestProcessorClient()->GetProcessor(), Processor::Stripe);
}

TEST(TestProcessorClientTest, QueuedDeclineIsThrownOnceThenItSucceeds) {
    TestProcessorClient client;
    client.QueuePaymentDeclined("card_declined", "Declined");
    EXPECT_THROW(
        client.CreatePayment("pm_1", 100, "USD", "k1", "", "", RetryPolicy::NoRetry(), false),
        PaymentDeclinedException);
    EXPECT_EQ(
        client.CreatePayment("pm_1", 100, "USD", "k2", "", "", RetryPolicy::NoRetry(), false).status,
        "COMPLETED");
    EXPECT_EQ(client.GetCreatePaymentCalls().size(), 2u);
}

TEST(TestProcessorClientTest, QueuedResultsComeBackInOrder) {
    TestProcessorClient client;
    PaymentResult first;
    first.paymentId = "first";
    PaymentResult second;
    second.paymentId = "second";
    client.QueuePaymentResult(first);
    client.QueuePaymentResult(second);
    EXPECT_EQ(client.CreatePayment("a", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false).paymentId, "first");
    EXPECT_EQ(client.CreatePayment("a", 1, "USD", "k", "", "", RetryPolicy::NoRetry(), false).paymentId, "second");
}

TEST(TestProcessorClientTest, CustomerCardAndSetupCallsAreRecorded) {
    TestProcessorClient client;
    CustomerResult customer = client.CreateCustomer("k1", "a@example.com", "Ada", "Lovelace");
    EXPECT_FALSE(customer.customerId.empty());
    EXPECT_EQ(client.GetCustomer("cus_9").customerId, "cus_9");

    CardSetup setup = client.BeginCardSave("k2", customer.customerId);
    EXPECT_FALSE(setup.clientSecret.empty());
    CardResult card = client.CreateCard("k3", setup.setupId, customer.customerId);
    EXPECT_EQ(card.last4, "4242");

    EXPECT_EQ(client.GetCreateCustomerCalls().size(), 1u);
    EXPECT_EQ(client.GetBeginCardSaveCalls()[0].customerId, customer.customerId);
    EXPECT_EQ(client.GetCreateCardCalls()[0].sourceId, setup.setupId);
}

TEST(TestProcessorClientTest, ListDisableRefundAndConnectionAreRecorded) {
    TestProcessorClient client;
    CardInfo info;
    info.cardId = "pm_1";
    info.enabled = true;
    client.QueueCardInfoList({info});
    ASSERT_EQ(client.ListCards("cus_1").size(), 1u);
    EXPECT_TRUE(client.ListCards("cus_1").empty());
    EXPECT_EQ(client.GetListCardsCalls().size(), 2u);

    client.DisableCard("pm_1");
    ASSERT_EQ(client.GetDisableCardCalls().size(), 1u);
    EXPECT_EQ(client.GetDisableCardCalls()[0], "pm_1");

    RefundResult refund = client.RefundPayment("pay_1", 500, "USD", "rk", "oops", RetryPolicy::NoRetry());
    EXPECT_EQ(refund.amountCents, 500);
    EXPECT_EQ(client.GetRefundPaymentCalls()[0].reason, "oops");
    client.QueueRefundError(std::make_exception_ptr(InvalidRequestException("x", "y")));
    EXPECT_THROW(client.RefundPayment("pay_1", 1, "USD", "rk2", "", RetryPolicy::NoRetry()),
        InvalidRequestException);

    ConnectionResult refused;
    refused.error = "Invalid API Key";
    client.QueueConnectionResult(refused);
    EXPECT_FALSE(client.TestConnection().ok);
    EXPECT_TRUE(client.TestConnection().ok);
    EXPECT_EQ(client.GetTestConnectionCallCount(), 2u);
}

}  // namespace
}  // namespace Test
}  // namespace Payments
