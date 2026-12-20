#include "business_logic/payments/processor_settings_store.h"

#include <sodium.h>

#include <stdexcept>

namespace Payments {

namespace {

std::string Prefix(const ProcessorMode& processorMode) {
    return "payment_" + std::string(ProcessorName(processorMode.processor)) + "_" +
        std::string(ModeName(processorMode.mode)) + "_";
}

int64_t ParseMicros(const std::string& text) {
    if (text.empty() || text.size() > 18) return 0;
    int64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return 0;
        value = value * 10 + (c - '0');
    }
    return value;
}

}  // namespace

std::string KeySecretName(const ProcessorMode& processorMode, KeyField field) {
    return Prefix(processorMode) + std::string(GetKeyFieldInfo(field).id);
}

std::string KeySavedAtSecretName(const ProcessorMode& processorMode, KeyField field) {
    return KeySecretName(processorMode, field) + "_saved_at";
}

std::string VerifiedSecretName(const ProcessorMode& processorMode) {
    return Prefix(processorMode) + "verified";
}

ProcessorMode ProcessorSettings::GetCurrent(Transaction& transaction) const {
    ProcessorMode current;  // Square, test
    if (auto processor = ParseProcessor(secrets_->LookupSecret(transaction, kPaymentProcessorSecret))) {
        current.processor = *processor;
    }
    if (auto mode = ParseMode(secrets_->LookupSecret(transaction, kPaymentModeSecret))) {
        current.mode = *mode;
    }
    return current;
}

ProcessorKeys ProcessorSettings::GetKeys(
    Transaction& transaction, const ProcessorMode& processorMode) const {
    ProcessorKeys keys;
    for (const KeyFieldInfo& info : KeyFieldsFor(processorMode.processor)) {
        std::string value = secrets_->LookupSecret(transaction, KeySecretName(processorMode, info.field));
        if (!value.empty()) {
            keys[info.field] = std::move(value);
        }
    }
    return keys;
}

std::vector<KeyStatus> ProcessorSettings::GetKeyStatuses(
    Transaction& transaction, const ProcessorMode& processorMode) const {
    std::vector<KeyStatus> statuses;
    for (const KeyFieldInfo& info : KeyFieldsFor(processorMode.processor)) {
        const std::string value =
            secrets_->LookupSecret(transaction, KeySecretName(processorMode, info.field));
        KeyStatus status;
        status.field = info.field;
        status.isSet = !value.empty();
        if (info.secret) {
            status.lastFour = MaskKey(value).lastFour;
        } else {
            status.publicValue = value;
        }
        status.savedAtMicros = ParseMicros(
            secrets_->LookupSecret(transaction, KeySavedAtSecretName(processorMode, info.field)));
        statuses.push_back(std::move(status));
    }
    return statuses;
}

Json::Value ProcessorSettings::GetPublicConfig(Transaction& transaction) const {
    const ProcessorMode current = GetCurrent(transaction);
    return BuildPaymentConfigJson(current, GetKeys(transaction, current));
}

void ProcessorSettings::SetKey(
    Transaction& transaction, const ProcessorMode& processorMode, KeyField field,
    const std::string& value, int64_t nowMicros) {
    if (GetKeyFieldInfo(field).processor != processorMode.processor) {
        throw std::invalid_argument("That key belongs to the other payment processor.");
    }
    if (value.empty()) {
        throw std::invalid_argument("A key can't be saved empty.");
    }
    const std::string problem = CheckKeyShape(processorMode.mode, field, value);
    if (!problem.empty()) {
        throw std::invalid_argument(problem);
    }
    secrets_->AddSecret(transaction, KeySecretName(processorMode, field), value);
    secrets_->AddSecret(
        transaction, KeySavedAtSecretName(processorMode, field), std::to_string(nowMicros));
    // The keys changed, so whatever passed before was for other keys.
    secrets_->AddSecret(transaction, VerifiedSecretName(processorMode), "");
}

std::string ProcessorSettings::Fingerprint(
    Transaction& transaction, const ProcessorMode& processorMode) const {
    const ProcessorKeys keys = GetKeys(transaction, processorMode);
    if (keys.empty()) return {};
    std::string text = DescribeProcessorMode(processorMode);
    for (const KeyFieldInfo& info : KeyFieldsFor(processorMode.processor)) {
        auto found = keys.find(info.field);
        text += "\n";
        text += info.id;
        text += "=";
        if (found != keys.end()) text += found->second;
    }
    if (sodium_init() < 0) return {};
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(text.data()), text.size());
    char hex[crypto_hash_sha256_BYTES * 2 + 1];
    sodium_bin2hex(hex, sizeof(hex), digest, sizeof(digest));
    return std::string(hex);
}

void ProcessorSettings::RecordConnectionPassed(
    Transaction& transaction, const ProcessorMode& processorMode) {
    secrets_->AddSecret(
        transaction, VerifiedSecretName(processorMode), Fingerprint(transaction, processorMode));
}

bool ProcessorSettings::HasPassedConnectionTest(
    Transaction& transaction, const ProcessorMode& processorMode) const {
    const std::string fingerprint = Fingerprint(transaction, processorMode);
    return !fingerprint.empty() &&
        secrets_->LookupSecret(transaction, VerifiedSecretName(processorMode)) == fingerprint;
}

SwitchResult ProcessorSettings::SwitchTo(Transaction& transaction, const ProcessorMode& target) {
    if (GetCurrent(transaction) == target) {
        return SwitchResult::AlreadyCurrent;
    }
    if (!HasAllKeys(target.processor, GetKeys(transaction, target))) {
        return SwitchResult::KeysIncomplete;
    }
    if (!HasPassedConnectionTest(transaction, target)) {
        return SwitchResult::ConnectionNotTested;
    }
    secrets_->AddSecret(transaction, kPaymentProcessorSecret, ProcessorName(target.processor));
    secrets_->AddSecret(transaction, kPaymentModeSecret, ModeName(target.mode));
    return SwitchResult::Switched;
}

RemoveResult ProcessorSettings::RemoveKeys(
    Transaction& transaction, const ProcessorMode& processorMode,
    int64_t activeRenewalsOnThisPair) {
    if (GetCurrent(transaction) == processorMode) {
        throw std::invalid_argument(
            "These are the keys in use. Switch to another processor or mode first.");
    }
    if (activeRenewalsOnThisPair > 0) {
        return RemoveResult::StillInUse;
    }
    for (const KeyFieldInfo& info : KeyFieldsFor(processorMode.processor)) {
        secrets_->AddSecret(transaction, KeySecretName(processorMode, info.field), "");
        secrets_->AddSecret(transaction, KeySavedAtSecretName(processorMode, info.field), "");
    }
    secrets_->AddSecret(transaction, VerifiedSecretName(processorMode), "");
    return RemoveResult::Removed;
}

}  // namespace Payments
