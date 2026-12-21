#include "paypal_client_test_util.h"

namespace PayPal {
namespace Test {

namespace {

Payments::Test::IdPrefixes PayPalIdPrefixes() {
    Payments::Test::IdPrefixes prefixes;
    prefixes.payment = "CAPTURE";
    prefixes.customer = "mc_test_";
    prefixes.setup = "SETUPTOKEN";
    prefixes.card = "PAYMENTTOKEN";
    prefixes.refund = "REFUND";
    return prefixes;
}

}  // namespace

TestPayPalClient::TestPayPalClient()
    : TestProcessorClient(Payments::Processor::PayPal, PayPalIdPrefixes()) {}

void TestPayPalClient::QueueCardDeclined(const std::string& issue, const std::string& message) {
    QueuePaymentDeclined(issue, message);
}

PayPalExtras::OrderResult TestPayPalClient::CreateOrder(
    int64_t amountCents,
    const std::string& currency,
    const std::string& idempotencyKey,
    const std::string& note) {
    createOrderCalls_.push_back({amountCents, currency, idempotencyKey, note});
    OrderResult result;
    result.orderId = "ORDER" + std::to_string(nextOrder_++);
    result.status = "CREATED";
    result.rawJson = "{}";
    return result;
}

bool TestPayPalClient::VerifyWebhook(
    const WebhookHeaders& headers, std::string_view rawBody, const std::string& webhookId) {
    verifyWebhookCalls_.push_back({headers, std::string(rawBody), webhookId});
    return webhooksVerify_;
}

TestPayPalClientPtr MakeTestPayPalClient() {
    return std::make_shared<TestPayPalClient>();
}

}  // namespace Test
}  // namespace PayPal
