#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/table_helpers/people.h"
#include "sql_util/database_access/transaction_provider.h"

namespace Secrets {

class SecretsHelper;
using SecretsHelperPtr = std::shared_ptr<SecretsHelper>;

}  // namespace Secrets {

namespace Mail {

class MailHelper;
using MailHelperPtr = std::shared_ptr<MailHelper>;

}

namespace Auth {

// What to tell someone who gives a reserved address (one nobody can receive
// mail at) for their account.
inline constexpr std::string_view kUnreachableEmailMessage =
    "Enter an email address you can receive mail at.";

struct PersonInfo {
    std::string email;
    std::string firstName;
    std::string lastName;
};

class PersonHelper {
public:
    PersonHelper(
        DatabaseHelper databaseHelper);
    PersonHelper() = delete;
    PersonHelper(const PersonHelper&) = default;
    PersonHelper& operator=(const PersonHelper&) = default;
    ~PersonHelper() = default;

    // Makes an account whose address is not verified yet, and mails its
    // activation link. Throws for a reserved address
    // (TableHelpers::IsReservedEmailAddress): nobody can receive mail there.
    void PreliminaryRegisterPerson(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        ::Mail::MailHelperPtr mailHelper,
        const PersonInfo& personInfo, 
        std::string_view password,
        bool sendEmail = true);
    // PreliminaryRegisterPerson for a caller who mustn't learn whether the
    // address already has an account. When it has one, nothing is made or
    // changed: the owner gets an email saying so, at the stored address, and
    // this returns false. True when a new account was made. A reserved address
    // throws std::invalid_argument, as it does there.
    //
    // Every other failure throws the same thing for both kinds of address, an
    // email that can't be written, a mail server that can't be reached and one
    // that refuses the address or the sender included, and both do the same slow
    // work.
    //
    // A new account is kept only when its email went out, so registering again
    // always works. When the mail server had the email and then refused it, or
    // stopped answering, that is logged and this returns false: what it refuses
    // can depend on the name in a new account's email, so throwing would tell
    // the caller which kind of address it was.
    bool RegisterPersonOrTellTheOwner(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        ::Mail::MailHelperPtr mailHelper,
        const PersonInfo& personInfo,
        std::string_view password);
    // Follows the activation link: verifies the address, and takes away every
    // Google and Microsoft link and every session made before that, because
    // whoever made the account may not own the address. The password stays.
    // Throws, changing none of that, when the secret is wrong or expired or
    // the account is already verified.
    void VerifyPersonEmail(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string_view encodedSecret);

    // Create a fully validated user. The optional `secrets` argument
    // controls Argon2id cost: production callers should pass their
    // SecretsHelper so the hash uses kAuthArgon2OpsLimit /
    // kAuthArgon2MemLimitKb (defaults MODERATE). Test/bootstrap callers
    // that don't supply secrets get a fast INTERACTIVE-cost hash so the
    // suite stays quick. Phase 2.5 of the security review.
    void CreateFullyValidatedUser(
        Transaction& transaction,
        const PersonInfo& personInfo,
        std::string_view password,
        Secrets::SecretsHelperPtr secrets = nullptr);

    bool IsPerson(
        Transaction& transaction,
        std::string_view email);
    bool LookupPerson(
        Transaction& transaction,
        int64_t id,
        PersonInfo& personInfo);
    bool LookupPerson(
        Transaction& transaction,
        std::string_view email,
        PersonInfo& personInfo,
        int64_t& id);
    bool VerifyPassword(
        Transaction& transaction,
        std::string_view email,
        std::string_view password);

    // Phase 5.3 of the security review: the high-level login path
    // that callers (the /api/login endpoint, mostly) should use
    // instead of VerifyPassword directly.
    //
    // Behavior:
    //   1. Looks up the person row.
    //   2. Verifies the submitted password against the stored
    //      Argon2id hash.
    //   3. Atomically updates `people.failed_login_attempts` and
    //      `people.locked_until`:
    //        - On success: failed_login_attempts = 0, locked_until = NULL
    //        - On failure: failed_login_attempts += 1 (and
    //          locked_until = now_us() + lockout_duration when the
    //          new count crosses the threshold)
    //   4. Returns a result struct describing the outcome.
    //
    // The lockout UPDATE uses a single atomic statement, so two
    // parallel attempts at the threshold can over-count by at most
    // one (acceptable). The lockout is committed by the time the
    // endpoint returns.
    //
    // A person without a sign-in (TableHelpers::IsNoSignInEmail) is
    // refused as an unknown address is, before any password is checked
    // and without counting a failure.
    //
    // VerifyPassword (above) remains for callers that don't want
    // the lockout side effect — e.g. tests that need to assert on
    // hash semantics directly. Endpoints in the live auth path go
    // through LoginPerson.
    struct LoginAttemptResult {
        // True iff the password matched AND the account was not
        // locked at the time of the attempt.
        bool success = false;
        // True iff this attempt's failure pushed the count over
        // the threshold and just set locked_until. Used to drive
        // the admin_alerts row insertion.
        bool justLocked = false;
        // Populated on success; -1 otherwise. Lookups go through
        // people.email which is CITEXT, so case-insensitive.
        int64_t personId = -1;
        // Post-update bookkeeping (for telemetry).
        int64_t failedLoginAttempts = 0;
        // 0 when the account is not locked.
        int64_t lockedUntil = 0;
    };
    LoginAttemptResult LoginPerson(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string_view password);

    // How CheckCurrentPassword ended.
    enum class CurrentPasswordResult {
        Right,
        Wrong,
        // Over the limit: the password was not looked at.
        TooManyAttempts,
    };
    // For every route that asks a SIGNED-IN person for their current password.
    // Limited as sign-in is, with its settings, but counted apart from it
    // (LoginGate::CheckBeforeCurrentPassword): wrong ones never lock the
    // account or use up its sign-ins. All those routes share the one count, so
    // a second route gives no more guesses.
    //
    // A wrong one is recorded in `transaction`: commit it though the caller
    // refuses the request, and before anything that could fail. A right one
    // isn't recorded. Checks for one account wait for each other until the
    // transaction ends, so guesses sent all at once can't pass the limit
    // together. A `clientIp` of "" skips the per-IP count.
    CurrentPasswordResult CheckCurrentPassword(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        int64_t personId,
        std::string_view password,
        std::string_view clientIp);

    // Every session and every remember-me token is made by one of the next
    // methods (CreateSessionToken, CreateDeviceToken, TryLoginWithDeviceToken).
    // Each returns false for a person without a sign-in, so no way of signing
    // in, present or future, can start a session for one.
    bool CreateSessionToken(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string& outToken);
    void SessionUsed(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        TransactionProviderPtr transactionProvider,
        std::string_view sessionToken);
    bool LookupPersonIdBySessionToken(
        Transaction& transaction,
        std::string_view sessionToken,
        int64_t& outPersonId);
    bool CreateDeviceToken(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view email,
        std::string& outTokenId,
        std::string& outBase64EncodedSecret);
    bool TryLoginWithDeviceToken(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view tokenId,
        std::string_view base64EncodedSecret,
        std::string& outTokenId,
        std::string& outBase64EncodedSecret);
    // Beta feedback 11.3: as above, and also says whose token it was. A token
    // another request rotated within the last 30 seconds (a second tab) is
    // accepted too, without rotating again: then outTokenId and
    // outBase64EncodedSecret come back EMPTY, since the browser already holds
    // the newer token and must keep it.
    bool TryLoginWithDeviceToken(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        std::string_view tokenId,
        std::string_view base64EncodedSecret,
        std::string& outTokenId,
        std::string& outBase64EncodedSecret,
        int64_t& outPersonId);
    // Updates the first and last names of the verified account `email`;
    // leave a name empty to keep it. personInfo.email is ignored: changing
    // the address is EmailChangeHelper's (security finding S3).
    bool UpdateInfo(
        Transaction& transaction,
        std::string_view email, 
        const PersonInfo& personInfo);
    // The optional `secrets` argument controls Argon2id cost — see
    // CreateFullyValidatedUser. Production callers (the
    // /api/update_user_password endpoint) pass their SecretsHelper.
    // Phase 2.5 of the security review.
    // Returns false for a person without a sign-in, who may not have a
    // password: QuickAccountHelper::GiveSignIn gives them an address first.
    bool UpdatePassword(
        Transaction& transaction,
        std::string_view email,
        std::string_view password,
        Secrets::SecretsHelperPtr secrets = nullptr);
    void DeletePerson(
        Transaction& transaction,
        std::string_view email);
    void LogoutPerson(
        Transaction& transaction,
        int64_t personId);

    // Role-based helpers
    StringArray GetRolesForUser(Transaction& transaction, int64_t personId);
    StringArray GetPermissionsForUser(Transaction& transaction, int64_t personId);

private:
    DatabaseHelper databaseHelper_;
    TableHelpers::People people_;
};

}  // namespace Auth {