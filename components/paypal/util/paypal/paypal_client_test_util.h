#pragma once

#include <memory>
#include <vector>

#include "paypal_client.h"
#include "util/payments/processor_client_test_util.h"

namespace PayPal {
namespace Test {

// Phase 26.1: the PayPal stand-in for tests. It records and answers exactly as
// Payments::Test::TestProcessorClient does, reports itself as PayPal, and makes
// up ids shaped like PayPal's (an order or capture id is 17 upper-case
// characters, a vault token a mix), and it is also the PayPal-only half
// (PayPalExtras), so code that makes an order for Card Fields or verifies a
// webhook is tested without a network.
class TestPayPalClient : public Payments::Test::TestProcessorClient, public PayPalExtras {
public:
    TestPayPalClient();

    // A declined card as PayPal words it (INSTRUMENT_DECLINED, ...).
    void QueueCardDeclined(
        const std::string& issue = "INSTRUMENT_DECLINED",
        const std::string& message = "The card was declined.");

    OrderResult CreateOrder(
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note) override;

    bool VerifyWebhook(
        const WebhookHeaders& headers,
        std::string_view rawBody,
        const std::string& webhookId) override;

    struct CreateOrderArgs {
        int64_t amountCents = 0;
        std::string currency;
        std::string idempotencyKey;
        std::string note;
    };
    struct VerifyWebhookArgs {
        WebhookHeaders headers;
        std::string rawBody;
        std::string webhookId;
    };

    const std::vector<CreateOrderArgs>& GetCreateOrderCalls() const { return createOrderCalls_; }
    const std::vector<VerifyWebhookArgs>& GetVerifyWebhookCalls() const { return verifyWebhookCalls_; }

    // What VerifyWebhook answers. True until a test says otherwise.
    void SetWebhooksVerify(bool verifies) { webhooksVerify_ = verifies; }

    // The value PayPal's sandbox takes in a `PayPal-Mock-Response` header to
    // answer a request as a declined card (its negative-testing trigger): the
    // walkthrough's declined renewal.
    static constexpr const char* kDeclineMockResponse = R"({"mock_application_codes":"INSTRUMENT_DECLINED"})";

private:
    std::vector<CreateOrderArgs> createOrderCalls_;
    std::vector<VerifyWebhookArgs> verifyWebhookCalls_;
    bool webhooksVerify_ = true;
    int nextOrder_ = 1;
};

using TestPayPalClientPtr = std::shared_ptr<TestPayPalClient>;

TestPayPalClientPtr MakeTestPayPalClient();

}  // namespace Test
}  // namespace PayPal
