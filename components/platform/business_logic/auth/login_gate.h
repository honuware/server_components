#pragma once

#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "util/secrets/secrets_helper.h"

namespace Auth {

// Phase 5.2 of the security review.
//
// LoginGate is the synchronous read-side of the rate-limit / lockout
// machinery. It runs BEFORE Argon2id on every login (and before the
// equivalent auth check for /api/verify and /api/remember) so a
// flooding attack stops at the gate, not at the password hasher.
//
// The gate's decision is read-only — it never updates state. The
// post-attempt write-behind path (Phase 5.4) records the outcome
// async via ThreadPool, and the lockout decision (Phase 5.3) lands
// in `people.locked_until` synchronously alongside the password
// verify.
//
// Three thresholds for login (all configurable as secrets):
//   - account-level: people.locked_until > now()  → AccountLocked
//   - per-email:     RecentFailureCountForEmail >= threshold  → RateLimitedEmail
//   - per-IP:        RecentFailureCountForIp    >= threshold  → RateLimitedIp
//
// Verify / remember are per-IP only — those flows don't have a
// confirmed email tied to the request.
//
// Every "denied" result turns into the same generic 429 to the
// client (Phase 5.7); the distinct enum values exist for logging /
// metrics inside the server.
enum class LoginGateResult {
    Allow,
    AccountLocked,
    RateLimitedEmail,
    RateLimitedIp,
    // CheckBeforeEmailChangeMail only: the signed-in account's own cap.
    RateLimitedAccount,
};

class LoginGate {
public:
    LoginGate(DatabaseHelper databaseHelper);
    LoginGate(const LoginGate&) = default;
    LoginGate& operator=(const LoginGate&) = default;
    ~LoginGate() = default;

    // Pre-flight check for /api/login. Reads people.locked_until,
    // per-email failure count, per-IP failure count; returns the
    // FIRST failing reason in that order. Email may be the
    // unverified value the user submitted — if no row matches,
    // the locked_until / per-email checks short-circuit (no row =>
    // not locked => zero failures).
    LoginGateResult CheckBeforeLogin(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string_view ip);

    // Pre-flight check for /api/verify. Per-IP only; verify doesn't
    // have a confirmed email.
    LoginGateResult CheckBeforeVerify(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view ip);

    // Pre-flight check for /api/remember. Per-IP only.
    LoginGateResult CheckBeforeRemember(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view ip);

    // Finishing website Phase 11: pre-flight check for /api/forgot_password.
    // Caps REQUESTS per email and per IP — every request counts, not just
    // failures — so the button can't be used to flood someone's inbox. Email
    // first, then IP, as for login. An unknown address is capped the same as
    // a known one; the gate never looks the account up.
    LoginGateResult CheckBeforeForgotPassword(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string_view ip);

    // Pre-flight check for /api/register, which emails whatever address it is
    // given. Caps requests per email and per IP, as
    // CheckBeforeForgotPassword does, over a window of its own: every one
    // counts, whether or not it made an account, by email first and then by
    // IP. The gate never looks the account up. A setting that is missing, or
    // isn't a whole number above zero, reads as its default.
    LoginGateResult CheckBeforeRegister(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string_view ip);

    // Check before a confirmation mail for a change of email address
    // (EmailChangeHelper::RequestChange). Caps MAILS per new address, so no
    // inbox can be flooded, then per account, so one member can't mail many
    // strangers. RequestChange records each mail it sends under both.
    LoginGateResult CheckBeforeEmailChangeMail(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view newEmail,
        int64_t personId);

    // What stands for the account in login_attempts.email_lower when its
    // confirmation mails are counted: "person:<id>". Not its address, which a
    // confirmed change replaces, and with it the count would start again. It
    // has no "@", so no address can equal it.
    static std::string EmailChangeAccountKey(int64_t personId);

    // Pre-flight check for /api/reset_password (a reset link being used).
    // Failures per IP only, like verify: the caller has no confirmed email.
    LoginGateResult CheckBeforeResetPassword(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view ip);

    // Pre-flight check for /api/paypal/webhook, before PayPal is asked about
    // an event. Per-IP only: events PayPal didn't vouch for, and those it is
    // still being asked about (LoginAttempts::RecordPendingAttempt).
    LoginGateResult CheckBeforePayPalWebhook(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view ip);

private:
    DatabaseHelper databaseHelper_;

    // Helper: read a numeric secret with a fallback default. The
    // gate is conservative — when a secret is missing or unparseable,
    // it falls back to the default rather than failing open.
    int64_t LookupInt64Secret(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view key,
        int64_t fallback);

    // As above, but the whole value must be a number above zero, or the
    // fallback is used: a cap of -1 would refuse everybody, and a window of 0
    // would refuse nobody.
    int64_t LookupPositiveInt64Secret(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view key,
        int64_t fallback);
};

}  // namespace Auth
