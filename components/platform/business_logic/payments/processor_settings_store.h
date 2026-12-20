#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "sql_util/database_access/transaction.h"
#include "util/payments/processor_settings.h"
#include "util/secrets/secrets_helper.h"

namespace Payments {

// Phase 13.3 (VAMP parity G19): a studio's payment settings, kept in
// config_secrets, which the secrets service encrypts at rest. Each studio has
// its own database, so each has its own processor, mode and keys (OQ-5: its
// own keys, no Stripe Connect).
//
// What is stored (every name starts `payment_`):
//   payment_processor, payment_mode               the current pair
//   payment_<processor>_<mode>_<field>            a key's value
//   payment_<processor>_<mode>_<field>_saved_at   when it was saved (micros)
//   payment_<processor>_<mode>_verified           a fingerprint of the keys that
//                                                 last passed Test connection
//
// A switch needs the pair's fingerprint to match the keys saved NOW, so
// changing any key after a passing test means testing again.
//
// Nothing here reaches a browser: GetKeys returns plaintext for server-side
// use (making a client), and everything the Payments page shows goes through
// GetKeyStatuses, which masks every secret.

// Secret names (also used by the app's seed and by tests).
inline constexpr std::string_view kPaymentProcessorSecret = "payment_processor";
inline constexpr std::string_view kPaymentModeSecret = "payment_mode";

std::string KeySecretName(const ProcessorMode& processorMode, KeyField field);
std::string KeySavedAtSecretName(const ProcessorMode& processorMode, KeyField field);
std::string VerifiedSecretName(const ProcessorMode& processorMode);

// One box on the Payments page, as it is sent to the browser.
struct KeyStatus {
    KeyField field = KeyField::SquareApplicationId;
    bool isSet = false;
    // A public key's value (the browser's card form uses it anyway); empty for
    // a secret.
    std::string publicValue;
    // A secret's last four characters (when it is long enough to show them).
    std::string lastFour;
    // Microseconds since the epoch; 0 when never saved.
    int64_t savedAtMicros = 0;
};

enum class SwitchResult {
    Switched,
    AlreadyCurrent,
    KeysIncomplete,        // the target pair is missing a key
    ConnectionNotTested,   // Test connection hasn't passed for these exact keys
};

enum class RemoveResult {
    Removed,
    StillInUse,            // active memberships renew on this pair's cards
};

class ProcessorSettings {
public:
    explicit ProcessorSettings(Secrets::SecretsHelperPtr secrets)
        : secrets_(std::move(secrets)) {}

    // The pair a new checkout or saved card uses. A studio that has never
    // chosen one is on Square in test mode, the state a fresh database starts
    // in; the app's seed sets what an existing studio really uses.
    ProcessorMode GetCurrent(Transaction& transaction) const;

    // The keys saved for the pair, plaintext. For making a client on the
    // server; never for a response.
    ProcessorKeys GetKeys(Transaction& transaction, const ProcessorMode& processorMode) const;

    // What the page shows for each of the processor's boxes, in order.
    std::vector<KeyStatus> GetKeyStatuses(
        Transaction& transaction, const ProcessorMode& processorMode) const;

    // The public answer for GET /api/payment_config: the current pair and its
    // public keys.
    Json::Value GetPublicConfig(Transaction& transaction) const;

    // Saves one key (and when). A changed key can no longer be switched to
    // until Test connection passes again. An empty value is refused: use
    // RemoveKeys to take a pair's keys away.
    // Throws std::invalid_argument on an empty value or one CheckKeyShape
    // refuses (the message is the sentence for the admin).
    void SetKey(
        Transaction& transaction, const ProcessorMode& processorMode, KeyField field,
        const std::string& value, int64_t nowMicros);

    // Remembers that Test connection passed for the keys saved now.
    void RecordConnectionPassed(Transaction& transaction, const ProcessorMode& processorMode);

    // True when the keys saved now are the ones that last passed.
    bool HasPassedConnectionTest(
        Transaction& transaction, const ProcessorMode& processorMode) const;

    // Makes `target` current, but only when it has all its keys and they have
    // passed Test connection. Nothing else about a switch is touched: saved
    // cards stay with the pair that holds them.
    SwitchResult SwitchTo(Transaction& transaction, const ProcessorMode& target);

    // Takes every key of the pair away. `activeRenewalsOnThisPair` is how many
    // active memberships renew on cards held by it (the app counts them);
    // while there are any, nothing is removed. The pair that is current can't
    // be removed either: switch away first.
    // Throws std::invalid_argument when the pair is the current one.
    RemoveResult RemoveKeys(
        Transaction& transaction, const ProcessorMode& processorMode,
        int64_t activeRenewalsOnThisPair);

private:
    // A fingerprint of the pair's saved keys (SHA-256, hex); empty when none.
    std::string Fingerprint(Transaction& transaction, const ProcessorMode& processorMode) const;

    Secrets::SecretsHelperPtr secrets_;
};

}  // namespace Payments
