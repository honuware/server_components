#include "processor_client_test_util.h"

namespace Payments {
namespace Test {

namespace {

template <typename Queue>
auto Pop(Queue& queue) {
    auto front = std::move(queue.front());
    queue.pop();
    return front;
}

}  // namespace

PaymentResult TestProcessorClient::CreatePayment(
    const std::string& sourceId, int64_t amountCents, const std::string& currency,
    const std::string& idempotencyKey, const std::string& note,
    const std::string& customerId, const RetryPolicy&, bool offSession) {
    createPaymentCalls_.push_back(
        {sourceId, amountCents, currency, idempotencyKey, note, customerId, offSession});
    if (!paymentResponses_.empty()) {
        auto next = Pop(paymentResponses_);
        if (std::holds_alternative<std::exception_ptr>(next)) {
            std::rethrow_exception(std::get<std::exception_ptr>(next));
        }
        return std::get<PaymentResult>(next);
    }
    PaymentResult result;
    result.paymentId = idPrefixes_.payment + std::to_string(createPaymentCalls_.size());
    result.status = "COMPLETED";
    result.amountCents = amountCents;
    result.currency = currency;
    return result;
}

CustomerResult TestProcessorClient::CreateCustomer(
    const std::string& idempotencyKey, const std::string& email,
    const std::string& firstName, const std::string& lastName) {
    createCustomerCalls_.push_back({idempotencyKey, email, firstName, lastName});
    if (!customerResponses_.empty()) return Pop(customerResponses_);
    CustomerResult result;
    result.customerId = idPrefixes_.customer + std::to_string(createCustomerCalls_.size());
    return result;
}

CustomerResult TestProcessorClient::GetCustomer(const std::string& customerId) {
    getCustomerCalls_.push_back(customerId);
    if (!customerResponses_.empty()) return Pop(customerResponses_);
    CustomerResult result;
    result.customerId = customerId;
    return result;
}

CardSetup TestProcessorClient::BeginCardSave(
    const std::string& idempotencyKey, const std::string& customerId) {
    beginCardSaveCalls_.push_back({idempotencyKey, customerId});
    if (!beginCardSaveResponses_.empty()) return Pop(beginCardSaveResponses_);
    CardSetup setup;
    setup.setupId = idPrefixes_.setup + std::to_string(beginCardSaveCalls_.size());
    setup.clientSecret = setup.setupId + "_secret";
    return setup;
}

CardResult TestProcessorClient::CreateCard(
    const std::string& idempotencyKey, const std::string& sourceId,
    const std::string& customerId) {
    createCardCalls_.push_back({idempotencyKey, sourceId, customerId});
    if (!createCardResponses_.empty()) return Pop(createCardResponses_);
    CardResult result;
    result.cardId = idPrefixes_.card + std::to_string(createCardCalls_.size());
    if (!idPrefixes_.cardCustomerSeparator.empty()) {
        result.cardId = customerId + idPrefixes_.cardCustomerSeparator + result.cardId;
    }
    result.brand = "VISA";
    result.last4 = "4242";
    result.expMonth = 12;
    result.expYear = 2099;
    return result;
}

std::vector<CardInfo> TestProcessorClient::ListCards(const std::string& customerId) {
    listCardsCalls_.push_back(customerId);
    if (!listCardsResponses_.empty()) return Pop(listCardsResponses_);
    return {};
}

void TestProcessorClient::DisableCard(const std::string& cardId) {
    disableCardCalls_.push_back(cardId);
}

RefundResult TestProcessorClient::RefundPayment(
    const std::string& paymentId, int64_t amountCents, const std::string& currency,
    const std::string& idempotencyKey, const std::string& reason, const RetryPolicy&) {
    refundCalls_.push_back({paymentId, amountCents, currency, idempotencyKey, reason});
    if (!refundResponses_.empty()) {
        auto next = Pop(refundResponses_);
        if (std::holds_alternative<std::exception_ptr>(next)) {
            std::rethrow_exception(std::get<std::exception_ptr>(next));
        }
        return std::get<RefundResult>(next);
    }
    RefundResult result;
    result.refundId = idPrefixes_.refund + std::to_string(refundCalls_.size());
    result.status = "COMPLETED";
    result.amountCents = amountCents;
    result.currency = currency;
    return result;
}

ConnectionResult TestProcessorClient::TestConnection() {
    ++testConnectionCalls_;
    if (!connectionResponses_.empty()) return Pop(connectionResponses_);
    ConnectionResult result;
    result.ok = true;
    result.accountName = "Test studio";
    return result;
}

void TestProcessorClient::QueuePaymentDeclined(const std::string& code, const std::string& detail) {
    paymentResponses_.push(std::make_exception_ptr(PaymentDeclinedException(code, detail)));
}

TestProcessorClientPtr MakeTestProcessorClient(Processor processor) {
    return std::make_shared<TestProcessorClient>(processor);
}

}  // namespace Test
}  // namespace Payments
