#include "stripe_client_test_util.h"

namespace Stripe {
namespace Test {

namespace {

Payments::Test::IdPrefixes StripeIdPrefixes() {
    Payments::Test::IdPrefixes prefixes;
    prefixes.payment = "pi_test_";
    prefixes.customer = "cus_test_";
    prefixes.setup = "seti_test_";
    prefixes.card = "pm_test_";
    prefixes.refund = "re_test_";
    return prefixes;
}

}  // namespace

TestStripeClient::TestStripeClient()
    : TestProcessorClient(Payments::Processor::Stripe, StripeIdPrefixes()) {}

void TestStripeClient::QueueCardDeclined(
    const std::string& declineCode, const std::string& message) {
    QueuePaymentDeclined(declineCode, message);
}

TestStripeClientPtr MakeTestStripeClient() {
    return std::make_shared<TestStripeClient>();
}

}  // namespace Test
}  // namespace Stripe
