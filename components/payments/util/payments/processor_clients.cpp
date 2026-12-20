#include "processor_clients.h"

namespace Payments {

namespace {

std::pair<int, int> KeyOf(const ProcessorMode& processorMode) {
    return {static_cast<int>(processorMode.processor), static_cast<int>(processorMode.mode)};
}

}  // namespace

ProcessorClientPtr ProcessorClients::For(const ProcessorMode& processorMode) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = clients_.find(KeyOf(processorMode));
    if (found != clients_.end()) {
        return found->second;
    }
    ProcessorClientPtr client = factory_(processorMode);
    if (client == nullptr) {
        throw InvalidRequestException(
            "processor_not_configured",
            "There are no " + std::string(ModeName(processorMode.mode)) + " keys for " +
                std::string(ProcessorName(processorMode.processor)) + ".");
    }
    clients_[KeyOf(processorMode)] = client;
    return client;
}

void ProcessorClients::Forget(const ProcessorMode& processorMode) {
    std::lock_guard<std::mutex> lock(mutex_);
    clients_.erase(KeyOf(processorMode));
}

PaymentResult ChargeSavedCard(
    ProcessorClients& clients,
    const SavedCardRef& card,
    int64_t amountCents,
    const std::string& currency,
    const std::string& idempotencyKey,
    const std::string& note) {
    return clients.For(card.heldBy)->CreatePayment(
        card.cardId, amountCents, currency, idempotencyKey, note, card.customerId,
        RetryPolicy::Default(), /*offSession=*/true);
}

}  // namespace Payments
