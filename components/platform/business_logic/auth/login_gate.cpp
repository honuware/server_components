#include "login_gate.h"

#include <charconv>
#include <stdexcept>
#include <system_error>

#include "db_schema/login_attempts.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "util/secrets/secret_keys.h"

namespace Auth {

namespace {

// Defensive defaults. If the secrets table is missing a row (e.g.
// fresh deploy that hasn't run PopulateConfigSecrets yet), the gate
// still has sensible behavior. These mirror the production values
// in secret_values.cpp; out-of-sync drift is fine since secrets
// override.
constexpr int64_t kDefaultLoginMaxFailuresPerEmail = 10;
constexpr int64_t kDefaultLoginMaxFailuresPerIp = 50;
constexpr int64_t kDefaultLoginFailureWindowMicros = 900LL * 1000000LL;  // 15 min
constexpr int64_t kDefaultVerifyMaxFailuresPerIp = 30;
constexpr int64_t kDefaultVerifyFailureWindowMicros = 900LL * 1000000LL;
constexpr int64_t kDefaultRememberMaxFailuresPerIp = 50;
constexpr int64_t kDefaultRememberFailureWindowMicros = 900LL * 1000000LL;
constexpr int64_t kDefaultPasswordResetMaxRequestsPerEmail = 5;
constexpr int64_t kDefaultPasswordResetMaxRequestsPerIp = 20;
constexpr int64_t kDefaultPasswordResetRequestWindowMicros = 3600LL * 1000000LL;  // 1 hour
constexpr int64_t kDefaultPasswordResetMaxFailuresPerIp = 30;
constexpr int64_t kDefaultPasswordResetFailureWindowMicros = 900LL * 1000000LL;
constexpr int64_t kDefaultPayPalWebhookMaxFailuresPerIp = 20;
constexpr int64_t kDefaultPayPalWebhookFailureWindowMicros = 900LL * 1000000LL;
constexpr int64_t kDefaultRegisterMaxRequestsPerEmail = 5;
constexpr int64_t kDefaultRegisterMaxRequestsPerIp = 20;
constexpr int64_t kDefaultRegisterRequestWindowMicros = 3600LL * 1000000LL;  // 1 hour
constexpr int64_t kDefaultEmailChangeMaxMailsPerAddress = 5;
constexpr int64_t kDefaultEmailChangeMaxMailsPerAccount = 5;
constexpr int64_t kDefaultEmailChangeMailWindowMicros = 3600LL * 1000000LL;  // 1 hour

}  // namespace

LoginGate::LoginGate(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t LoginGate::LookupInt64Secret(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view key,
    int64_t fallback) {
    if (!secrets) return fallback;
    std::string val = secrets->LookupSecret(transaction, key);
    if (val.empty()) return fallback;
    try {
        return std::stoll(val);
    } catch (...) {
        return fallback;
    }
}

int64_t LoginGate::LookupPositiveInt64Secret(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view key,
    int64_t fallback) {
    if (!secrets) return fallback;
    const std::string text = secrets->LookupSecret(transaction, key);
    int64_t value = 0;
    const char* end = text.data() + text.size();
    const auto [parsedTo, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc() || parsedTo != end || value <= 0) return fallback;
    return value;
}

LoginGateResult LoginGate::CheckBeforeLogin(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view email,
    std::string_view ip) {

    // Account-level lockout — single SELECT against people. Reads
    // locked_until and compares against now_us(). When the account
    // doesn't exist, the row count is 0 and we fall through to the
    // failure-count checks (which on an unknown email also count
    // zero, by design — we don't enumerate accounts).
    if (!email.empty()) {
        std::string lockedUntilStr = transaction.RunSqlStatementReturningOneValue(
            "SELECT COALESCE(MAX(locked_until), 0) FROM people "
            "WHERE email = $1",
            std::string(email));
        int64_t lockedUntil = 0;
        try {
            lockedUntil = std::stoll(lockedUntilStr);
        } catch (...) {
            lockedUntil = 0;
        }
        if (lockedUntil > 0) {
            std::string nowStr = transaction.RunSqlStatementReturningOneValue(
                "SELECT now_us()");
            int64_t nowUs = 0;
            try {
                nowUs = std::stoll(nowStr);
            } catch (...) {
                nowUs = 0;
            }
            if (lockedUntil > nowUs) {
                return LoginGateResult::AccountLocked;
            }
        }
    }

    return CheckFailures(
        transaction, secrets, email, ip, DbSchema::kLoginAttemptsKindLogin);
}

LoginGateResult LoginGate::CheckBeforeCurrentPassword(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    int64_t personId,
    std::string_view ip) {
    const LoginGateResult result = CheckFailures(
        transaction, secrets, AccountKey(personId), ip,
        DbSchema::kLoginAttemptsKindCurrentPassword);
    return result == LoginGateResult::RateLimitedEmail
        ? LoginGateResult::RateLimitedAccount
        : result;
}

LoginGateResult LoginGate::CheckFailures(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view who,
    std::string_view ip,
    std::string_view kind) {
    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthLoginFailureWindowInMicros,
        kDefaultLoginFailureWindowMicros);
    int64_t emailThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthLoginMaxFailuresPerEmailPerWindow,
        kDefaultLoginMaxFailuresPerEmail);
    int64_t ipThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthLoginMaxFailuresPerIpPerWindow,
        kDefaultLoginMaxFailuresPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);

    // Per-email (or per-account) check. Empty input skips, since
    // there's no bucket to compare against.
    if (!who.empty()) {
        int64_t emailFailures = attempts.RecentFailureCountForEmail(
            transaction, who, kind, windowMicros);
        if (emailFailures >= emailThreshold) {
            return LoginGateResult::RateLimitedEmail;
        }
    }

    // Per-IP check. Skip when the resolver couldn't determine an IP
    // (running locally without a proxy, etc.) — the gate should not
    // false-positive on requests where the IP plumbing is incomplete.
    if (!ip.empty()) {
        int64_t ipFailures = attempts.RecentFailureCountForIp(
            transaction, ip, kind, windowMicros);
        if (ipFailures >= ipThreshold) {
            return LoginGateResult::RateLimitedIp;
        }
    }

    return LoginGateResult::Allow;
}

LoginGateResult LoginGate::CheckBeforeVerify(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view ip) {
    if (ip.empty()) return LoginGateResult::Allow;

    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthVerifyFailureWindowInMicros,
        kDefaultVerifyFailureWindowMicros);
    int64_t ipThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthVerifyMaxFailuresPerIpPerWindow,
        kDefaultVerifyMaxFailuresPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    int64_t ipFailures = attempts.RecentFailureCountForIp(
        transaction, ip,
        DbSchema::kLoginAttemptsKindVerify,
        windowMicros);
    if (ipFailures >= ipThreshold) {
        return LoginGateResult::RateLimitedIp;
    }
    return LoginGateResult::Allow;
}

LoginGateResult LoginGate::CheckBeforeRemember(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view ip) {
    if (ip.empty()) return LoginGateResult::Allow;

    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthRememberFailureWindowInMicros,
        kDefaultRememberFailureWindowMicros);
    int64_t ipThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthRememberMaxFailuresPerIpPerWindow,
        kDefaultRememberMaxFailuresPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    int64_t ipFailures = attempts.RecentFailureCountForIp(
        transaction, ip,
        DbSchema::kLoginAttemptsKindRemember,
        windowMicros);
    if (ipFailures >= ipThreshold) {
        return LoginGateResult::RateLimitedIp;
    }
    return LoginGateResult::Allow;
}

LoginGateResult LoginGate::CheckBeforeForgotPassword(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view email,
    std::string_view ip) {
    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthPasswordResetRequestWindowInMicros,
        kDefaultPasswordResetRequestWindowMicros);
    int64_t emailThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthPasswordResetMaxRequestsPerEmailPerWindow,
        kDefaultPasswordResetMaxRequestsPerEmail);
    int64_t ipThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthPasswordResetMaxRequestsPerIpPerWindow,
        kDefaultPasswordResetMaxRequestsPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    if (!email.empty()) {
        int64_t emailRequests = attempts.RecentAttemptCountForEmail(
            transaction, email,
            DbSchema::kLoginAttemptsKindPasswordResetRequest,
            windowMicros);
        if (emailRequests >= emailThreshold) {
            return LoginGateResult::RateLimitedEmail;
        }
    }
    if (!ip.empty()) {
        int64_t ipRequests = attempts.RecentAttemptCountForIp(
            transaction, ip,
            DbSchema::kLoginAttemptsKindPasswordResetRequest,
            windowMicros);
        if (ipRequests >= ipThreshold) {
            return LoginGateResult::RateLimitedIp;
        }
    }
    return LoginGateResult::Allow;
}

LoginGateResult LoginGate::CheckBeforeRegister(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view email,
    std::string_view ip) {
    const int64_t windowMicros = LookupPositiveInt64Secret(
        transaction, secrets,
        Secrets::kAuthRegisterRequestWindowInMicros,
        kDefaultRegisterRequestWindowMicros);
    const int64_t emailThreshold = LookupPositiveInt64Secret(
        transaction, secrets,
        Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow,
        kDefaultRegisterMaxRequestsPerEmail);
    const int64_t ipThreshold = LookupPositiveInt64Secret(
        transaction, secrets,
        Secrets::kAuthRegisterMaxRequestsPerIpPerWindow,
        kDefaultRegisterMaxRequestsPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    if (!email.empty()) {
        int64_t emailRequests = attempts.RecentAttemptCountForEmail(
            transaction, email,
            DbSchema::kLoginAttemptsKindRegister,
            windowMicros);
        if (emailRequests >= emailThreshold) {
            return LoginGateResult::RateLimitedEmail;
        }
    }
    if (!ip.empty()) {
        int64_t ipRequests = attempts.RecentAttemptCountForIp(
            transaction, ip,
            DbSchema::kLoginAttemptsKindRegister,
            windowMicros);
        if (ipRequests >= ipThreshold) {
            return LoginGateResult::RateLimitedIp;
        }
    }
    return LoginGateResult::Allow;
}

std::string LoginGate::AccountKey(int64_t personId) {
    return "person:" + std::to_string(personId);
}

LoginGateResult LoginGate::CheckBeforeEmailChangeMail(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view newEmail,
    int64_t personId) {
    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthEmailChangeMailWindowInMicros,
        kDefaultEmailChangeMailWindowMicros);
    int64_t addressThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow,
        kDefaultEmailChangeMaxMailsPerAddress);
    int64_t accountThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow,
        kDefaultEmailChangeMaxMailsPerAccount);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    int64_t addressMails = attempts.RecentAttemptCountForEmail(
        transaction, newEmail,
        DbSchema::kLoginAttemptsKindEmailChange,
        windowMicros);
    if (addressMails >= addressThreshold) {
        return LoginGateResult::RateLimitedEmail;
    }
    int64_t accountMails = attempts.RecentAttemptCountForEmail(
        transaction, AccountKey(personId),
        DbSchema::kLoginAttemptsKindEmailChange,
        windowMicros);
    if (accountMails >= accountThreshold) {
        return LoginGateResult::RateLimitedAccount;
    }
    return LoginGateResult::Allow;
}

LoginGateResult LoginGate::CheckBeforeResetPassword(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view ip) {
    if (ip.empty()) return LoginGateResult::Allow;

    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthPasswordResetFailureWindowInMicros,
        kDefaultPasswordResetFailureWindowMicros);
    int64_t ipThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kAuthPasswordResetMaxFailuresPerIpPerWindow,
        kDefaultPasswordResetMaxFailuresPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    int64_t ipFailures = attempts.RecentFailureCountForIp(
        transaction, ip,
        DbSchema::kLoginAttemptsKindPasswordReset,
        windowMicros);
    if (ipFailures >= ipThreshold) {
        return LoginGateResult::RateLimitedIp;
    }
    return LoginGateResult::Allow;
}

LoginGateResult LoginGate::CheckBeforePayPalWebhook(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    std::string_view ip) {
    if (ip.empty()) return LoginGateResult::Allow;

    int64_t windowMicros = LookupInt64Secret(
        transaction, secrets,
        Secrets::kPayPalWebhookFailureWindowInMicros,
        kDefaultPayPalWebhookFailureWindowMicros);
    int64_t ipThreshold = LookupInt64Secret(
        transaction, secrets,
        Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow,
        kDefaultPayPalWebhookMaxFailuresPerIp);

    TableHelpers::LoginAttempts attempts(databaseHelper_);
    int64_t ipFailures = attempts.RecentFailureCountForIp(
        transaction, ip,
        DbSchema::kLoginAttemptsKindPayPalWebhook,
        windowMicros);
    if (ipFailures >= ipThreshold) {
        return LoginGateResult::RateLimitedIp;
    }
    return LoginGateResult::Allow;
}

}  // namespace Auth
