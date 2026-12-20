#include "authorize_net_client_test_util.h"

namespace AuthorizeNet {
namespace Test {

namespace {

Payments::Test::IdPrefixes AuthorizeNetIdPrefixes() {
    Payments::Test::IdPrefixes prefixes;
    prefixes.payment = "60000";
    prefixes.customer = "50000";
    prefixes.setup = "";
    // The card's id carries its customer profile: 50000, then the payment profile.
    prefixes.card = "50001:7000";
    prefixes.refund = "61000";
    return prefixes;
}

}  // namespace

TestAuthorizeNetClient::TestAuthorizeNetClient()
    : TestProcessorClient(Payments::Processor::AuthorizeNet, AuthorizeNetIdPrefixes()) {}

void TestAuthorizeNetClient::QueueCardDeclined(const std::string& errorCode, const std::string& message) {
    QueuePaymentDeclined(errorCode, message);
}

TestAuthorizeNetClientPtr MakeTestAuthorizeNetClient() {
    return std::make_shared<TestAuthorizeNetClient>();
}

}  // namespace Test
}  // namespace AuthorizeNet
