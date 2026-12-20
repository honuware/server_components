#include "paypal_client_test_util.h"

#include <gtest/gtest.h>

#include <string>

namespace PayPal {
namespace Test {
namespace {

TEST(TestPayPalClientTest, ReportsItselfAsPayPal) {
    TestPayPalClientPtr client = MakeTestPayPalClient();
    EXPECT_EQ(client->GetProcessor(), Payments::Processor::PayPal);
}

TEST(TestPayPalClientTest, IsBothHalvesOfAPayPalClient) {
    TestPayPalClientPtr client = MakeTestPayPalClient();
    Payments::ProcessorClientPtr asProcessor = client;
    EXPECT_NE(AsPayPalExtras(asProcessor), nullptr);
}

TEST(TestPayPalClientTest, MakesOrdersAndRecordsThem) {
    TestPayPalClient client;
    PayPalExtras::OrderResult first = client.CreateOrder(2500, "USD", "idem-1", "Drop-in");
    PayPalExtras::OrderResult second = client.CreateOrder(900, "USD", "idem-2", "");
    EXPECT_NE(first.orderId, second.orderId);
    EXPECT_EQ(first.status, "CREATED");
    ASSERT_EQ(client.GetCreateOrderCalls().size(), 2u);
    EXPECT_EQ(client.GetCreateOrderCalls()[0].amountCents, 2500);
    EXPECT_EQ(client.GetCreateOrderCalls()[0].note, "Drop-in");
}

TEST(TestPayPalClientTest, VerifiesWebhooksUntilToldNotTo) {
    TestPayPalClient client;
    PayPalExtras::WebhookHeaders headers;
    headers.transmissionId = "tid";
    EXPECT_TRUE(client.VerifyWebhook(headers, "{}", "WEBHOOK1"));
    client.SetWebhooksVerify(false);
    EXPECT_FALSE(client.VerifyWebhook(headers, "{}", "WEBHOOK1"));
    ASSERT_EQ(client.GetVerifyWebhookCalls().size(), 2u);
    EXPECT_EQ(client.GetVerifyWebhookCalls()[0].webhookId, "WEBHOOK1");
    EXPECT_EQ(client.GetVerifyWebhookCalls()[0].headers.transmissionId, "tid");
}

TEST(TestPayPalClientTest, ADeclineIsAPaymentDeclinedException) {
    TestPayPalClient client;
    client.QueueCardDeclined();
    EXPECT_THROW(client.CreatePayment("ORDER1", 100, "USD", "k", "", "", Payments::RetryPolicy::Default(), false),
                 Payments::PaymentDeclinedException);
}

TEST(TestPayPalClientTest, NamesTheSandboxDeclineTrigger) {
    EXPECT_NE(std::string(TestPayPalClient::kDeclineMockResponse).find("INSTRUMENT_DECLINED"), std::string::npos);
}

TEST(TestPayPalClientTest, IdsLookLikePayPalsNotStripes) {
    TestPayPalClient client;
    Payments::PaymentResult payment =
        client.CreatePayment("ORDER1", 100, "USD", "k", "", "", Payments::RetryPolicy::Default(), false);
    EXPECT_EQ(payment.paymentId.rfind("CAPTURE", 0), 0u);
    EXPECT_EQ(client.BeginCardSave("k", "mc_1").setupId.rfind("SETUPTOKEN", 0), 0u);
}

}  // namespace
}  // namespace Test
}  // namespace PayPal
