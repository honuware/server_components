#pragma once

#include <memory>

#include "util/payments/processor_client_test_util.h"

namespace AuthorizeNet {
namespace Test {

// Phase 26.2: the Authorize.Net stand-in for tests. It records and answers
// exactly as Payments::Test::TestProcessorClient does, reports itself as
// Authorize.Net, and makes up ids shaped like its own (numeric transaction and
// profile ids, and a saved card's `<customer profile>:<payment profile>`), so
// code that splits a card id is exercised with the right kind.
class TestAuthorizeNetClient : public Payments::Test::TestProcessorClient {
public:
    TestAuthorizeNetClient();

    // A declined card as Authorize.Net words it (error 2, "This transaction has
    // been declined.").
    void QueueCardDeclined(
        const std::string& errorCode = "2",
        const std::string& message = "This transaction has been declined.");

    // The ZIP code that makes Authorize.Net's sandbox decline a charge: the
    // walkthrough's declined renewal.
    static constexpr const char* kDeclinedZip = "46282";
};

using TestAuthorizeNetClientPtr = std::shared_ptr<TestAuthorizeNetClient>;

TestAuthorizeNetClientPtr MakeTestAuthorizeNetClient();

}  // namespace Test
}  // namespace AuthorizeNet
