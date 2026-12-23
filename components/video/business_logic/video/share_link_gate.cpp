#include "business_logic/video/share_link_gate.h"

#include <stdexcept>
#include <string>

#include "sql_util/table_helpers/login_attempts.h"

namespace Video {

namespace {

// A setting that is missing or unreadable falls back, never to "no limit".
int64_t Setting(
    Transaction& transaction,
    const Secrets::SecretsHelperPtr& secrets,
    std::string_view name,
    int64_t fallback) {
    if (!secrets) {
        return fallback;
    }
    try {
        const int64_t value = std::stoll(secrets->LookupSecret(transaction, name));
        return value > 0 ? value : fallback;
    } catch (const std::logic_error&) {
        return fallback;
    }
}

}  // namespace

ShareLinkGate::ShareLinkGate(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

bool ShareLinkGate::Allows(
    Transaction& transaction, Secrets::SecretsHelperPtr secrets, std::string_view ip) const {
    if (ip.empty()) {
        return true;
    }
    const int64_t failures = TableHelpers::LoginAttempts(databaseHelper_).RecentFailureCountForIp(
        transaction, ip, kShareLinkAttemptKind,
        Setting(transaction, secrets, kShareLinkFailureWindowSetting, kDefaultFailureWindowUs));
    return failures < Setting(
        transaction, secrets, kShareLinkMaxFailuresPerIpSetting, kDefaultMaxFailuresPerIp);
}

void ShareLinkGate::RecordFailure(Transaction& transaction, std::string_view ip) const {
    TableHelpers::LoginAttempts(databaseHelper_).RecordAttempt(
        transaction, /*emailLower=*/"", ip, kShareLinkAttemptKind, /*success=*/false);
}

}  // namespace Video
