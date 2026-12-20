#pragma once

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "processor_client.h"

namespace Payments {

// Phase 13.1 (VAMP parity G19): one client per processor-and-mode pair, made
// when first asked for and kept.
//
// A studio that has switched processors still has members whose saved cards
// live with the old one. A renewal must charge such a card through the pair
// that HOLDS it, not through whichever is current, so code that charges asks
// For(card's pair) and never for "the" client.
class ProcessorClients {
public:
    // Makes the client for a pair, or returns nullptr when the studio has no
    // keys for it. The app supplies this: it knows where the keys are.
    using Factory = std::function<ProcessorClientPtr(const ProcessorMode&)>;

    explicit ProcessorClients(Factory factory) : factory_(std::move(factory)) {}

    // The client for the pair, made on first use. Throws
    // InvalidRequestException (code `processor_not_configured`) when the
    // factory has none: a card held by a pair whose keys were removed can't be
    // charged, and saying so beats charging it somewhere else.
    ProcessorClientPtr For(const ProcessorMode& processorMode);

    // Forgets the pair's client, so the next For makes a fresh one. Called when
    // its keys change.
    void Forget(const ProcessorMode& processorMode);

private:
    Factory factory_;
    std::mutex mutex_;
    std::map<std::pair<int, int>, ProcessorClientPtr> clients_;
};

// A card as the app saved it: which pair holds it, and the ids that pair knows.
struct SavedCardRef {
    ProcessorMode heldBy;
    std::string customerId;
    std::string cardId;
};

// Charges a saved card for a renewal (the customer isn't there), through the
// processor and mode that hold it. Throws PaymentDeclinedException when the
// card is declined, whichever processor it is.
PaymentResult ChargeSavedCard(
    ProcessorClients& clients,
    const SavedCardRef& card,
    int64_t amountCents,
    const std::string& currency,
    const std::string& idempotencyKey,
    const std::string& note = "");

}  // namespace Payments
