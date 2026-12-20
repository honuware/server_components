#pragma once

#include <exception>
#include <memory>
#include <queue>
#include <string>
#include <variant>
#include <vector>

#include "processor_client.h"

namespace Payments {
namespace Test {

// What each call was given, for a test to check.
struct CreatePaymentArgs {
    std::string sourceId;
    int64_t amountCents = 0;
    std::string currency;
    std::string idempotencyKey;
    std::string note;
    std::string customerId;
    bool offSession = false;
};

struct CreateCustomerArgs {
    std::string idempotencyKey;
    std::string email;
    std::string firstName;
    std::string lastName;
};

struct BeginCardSaveArgs {
    std::string idempotencyKey;
    std::string customerId;
};

struct CreateCardArgs {
    std::string idempotencyKey;
    std::string sourceId;
    std::string customerId;
};

struct RefundPaymentArgs {
    std::string paymentId;
    int64_t amountCents = 0;
    std::string currency;
    std::string idempotencyKey;
    std::string reason;
};

// The start of each kind of id a double makes up when nothing is queued, so a
// double standing in for Stripe can hand out ids that look like Stripe's.
struct IdPrefixes {
    std::string payment = "test_payment_";
    std::string customer = "test_customer_";
    std::string setup = "test_setup_";
    std::string card = "test_card_";
    // When not empty, a card's id is the id of the customer it was saved for,
    // this, then `card` and a count (Authorize.Net's `<customer>:<card>`).
    std::string cardCustomerSeparator;
    std::string refund = "test_refund_";
};

// A ProcessorClient for tests, standing in for either processor. Each call is
// recorded; each answers from a queue of results or errors, and with a
// plausible success when its queue is empty, so a test only queues what it
// cares about.
class TestProcessorClient : public ProcessorClient {
public:
    explicit TestProcessorClient(
        Processor processor = Processor::Stripe, IdPrefixes idPrefixes = {})
        : processor_(processor), idPrefixes_(std::move(idPrefixes)) {}
    TestProcessorClient(const TestProcessorClient&) = delete;
    TestProcessorClient& operator=(const TestProcessorClient&) = delete;
    ~TestProcessorClient() override = default;

    Processor GetProcessor() const override { return processor_; }

    PaymentResult CreatePayment(
        const std::string& sourceId, int64_t amountCents, const std::string& currency,
        const std::string& idempotencyKey, const std::string& note,
        const std::string& customerId, const RetryPolicy& retryPolicy,
        bool offSession) override;
    CustomerResult CreateCustomer(
        const std::string& idempotencyKey, const std::string& email,
        const std::string& firstName, const std::string& lastName) override;
    CustomerResult GetCustomer(const std::string& customerId) override;
    CardSetup BeginCardSave(
        const std::string& idempotencyKey, const std::string& customerId) override;
    CardResult CreateCard(
        const std::string& idempotencyKey, const std::string& sourceId,
        const std::string& customerId) override;
    std::vector<CardInfo> ListCards(const std::string& customerId) override;
    void DisableCard(const std::string& cardId) override;
    RefundResult RefundPayment(
        const std::string& paymentId, int64_t amountCents, const std::string& currency,
        const std::string& idempotencyKey, const std::string& reason,
        const RetryPolicy& retryPolicy) override;
    ConnectionResult TestConnection() override;

    // Recorded calls.
    const std::vector<CreatePaymentArgs>& GetCreatePaymentCalls() const { return createPaymentCalls_; }
    const std::vector<CreateCustomerArgs>& GetCreateCustomerCalls() const { return createCustomerCalls_; }
    const std::vector<BeginCardSaveArgs>& GetBeginCardSaveCalls() const { return beginCardSaveCalls_; }
    const std::vector<CreateCardArgs>& GetCreateCardCalls() const { return createCardCalls_; }
    const std::vector<std::string>& GetListCardsCalls() const { return listCardsCalls_; }
    const std::vector<std::string>& GetDisableCardCalls() const { return disableCardCalls_; }
    const std::vector<RefundPaymentArgs>& GetRefundPaymentCalls() const { return refundCalls_; }
    size_t GetTestConnectionCallCount() const { return testConnectionCalls_; }

    // Queued answers, used first-in first-out.
    void QueuePaymentResult(PaymentResult result) { paymentResponses_.push(std::move(result)); }
    void QueuePaymentError(std::exception_ptr error) { paymentResponses_.push(error); }
    // A declined card, as either processor reports it.
    void QueuePaymentDeclined(
        const std::string& code = "card_declined",
        const std::string& detail = "Your card was declined.");
    void QueueCustomerResult(CustomerResult result) { customerResponses_.push(std::move(result)); }
    void QueueBeginCardSaveResult(CardSetup setup) { beginCardSaveResponses_.push(std::move(setup)); }
    void QueueCreateCardResult(CardResult result) { createCardResponses_.push(std::move(result)); }
    void QueueCardInfoList(std::vector<CardInfo> cards) { listCardsResponses_.push(std::move(cards)); }
    void QueueRefundResult(RefundResult result) { refundResponses_.push(std::move(result)); }
    void QueueRefundError(std::exception_ptr error) { refundResponses_.push(error); }
    void QueueConnectionResult(ConnectionResult result) { connectionResponses_.push(std::move(result)); }

private:
    Processor processor_;
    IdPrefixes idPrefixes_;

    std::vector<CreatePaymentArgs> createPaymentCalls_;
    std::vector<CreateCustomerArgs> createCustomerCalls_;
    std::vector<std::string> getCustomerCalls_;
    std::vector<BeginCardSaveArgs> beginCardSaveCalls_;
    std::vector<CreateCardArgs> createCardCalls_;
    std::vector<std::string> listCardsCalls_;
    std::vector<std::string> disableCardCalls_;
    std::vector<RefundPaymentArgs> refundCalls_;
    size_t testConnectionCalls_ = 0;

    std::queue<std::variant<PaymentResult, std::exception_ptr>> paymentResponses_;
    std::queue<CustomerResult> customerResponses_;
    std::queue<CardSetup> beginCardSaveResponses_;
    std::queue<CardResult> createCardResponses_;
    std::queue<std::vector<CardInfo>> listCardsResponses_;
    std::queue<std::variant<RefundResult, std::exception_ptr>> refundResponses_;
    std::queue<ConnectionResult> connectionResponses_;
};

using TestProcessorClientPtr = std::shared_ptr<TestProcessorClient>;

TestProcessorClientPtr MakeTestProcessorClient(Processor processor = Processor::Stripe);

}  // namespace Test
}  // namespace Payments
