#pragma once

#include <memory>

#include "util/payments/processor_client_test_util.h"

namespace Stripe {
namespace Test {

// Phase 13.2: the Stripe stand-in for tests. It records and answers exactly as
// Payments::Test::TestProcessorClient does, and reports itself as Stripe and
// makes up ids shaped like Stripe's (pi_, cus_, seti_, pm_, re_), so code that
// tells them apart by prefix (CreateCard takes a seti_ or pm_ id) is exercised
// with the right kind.
class TestStripeClient : public Payments::Test::TestProcessorClient {
public:
    TestStripeClient();

    // A declined card as Stripe words it (card_declined / generic_decline,
    // insufficient_funds, ...).
    void QueueCardDeclined(
        const std::string& declineCode = "generic_decline",
        const std::string& message = "Your card was declined.");

    // The test card Stripe documents for a charge that succeeds the first time
    // and is declined afterwards.
    static constexpr const char* kDeclinedAfterAttachCard = "4000000000000341";
};

using TestStripeClientPtr = std::shared_ptr<TestStripeClient>;

TestStripeClientPtr MakeTestStripeClient();

}  // namespace Test
}  // namespace Stripe
