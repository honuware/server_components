#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/table_helpers/email_verifications.h"
#include "sql_util/table_helpers/people.h"
#include "util/mail/mail_helper.h"
#include "util/secrets/secrets_helper.h"

namespace Auth {

// How RequestChange ended.
enum class EmailChangeRequestOutcome {
    // The confirmation link went to the new address. The account keeps its
    // old one until the link is followed.
    Mailed,
    // The new address is the account's own (in any case): nothing to change,
    // and no password asked for, so a form that always sends the email with
    // the names still saves the names alone.
    Unchanged,
    // The current password was missing or wrong.
    WrongPassword,
    // The current password was wrong, and this try is the one that locked the
    // account. Answer it as WrongPassword, and log the lock.
    WrongPasswordLockedAccount,
    // The account has no password to check (one made by a Google sign-in).
    // Forgot password sets one.
    NoPassword,
    // Not an address we can mail, or a reserved one
    // (TableHelpers::IsReservedEmailAddress).
    InvalidAddress,
    // Another account already has the address.
    AddressTaken,
    // The account is over its sign-in limit, or locked: the password was not
    // looked at (LoginGate::CheckBeforeLogin).
    TooManyPasswordAttempts,
    // The new address or the account has had its confirmation mails for now
    // (LoginGate::CheckBeforeEmailChangeMail).
    TooManyMails,
};

// How ConfirmChange ended. Every way a link can be bad — no such account, no
// link, a wrong secret or new address, an expired link — is the single
// InvalidLink.
enum class EmailChangeConfirmOutcome {
    Changed,
    InvalidLink,
    // The link was good, but another account took the address meanwhile. The
    // link is spent.
    AddressTaken,
};

struct EmailChangeConfirmResult {
    EmailChangeConfirmOutcome outcome = EmailChangeConfirmOutcome::InvalidLink;
    // The account and its two addresses; set only when the outcome is Changed.
    int64_t personId = 0;
    std::string oldEmail;
    std::string newEmail;
};

// Security finding S3: a signed-in member changes their email address. Before,
// /api/set_user_info wrote any unused address straight into people.email and
// the account stayed verified, so a Google sign-in by that address's real
// owner joined the account. Now:
//   - asking needs the current password, and mails a one-use link to the NEW
//     address; people.email does not change;
//   - following the link changes it, and the OLD address is told;
//   - the pending change is the person's one email_verifications row (a
//     verified person has no other), holding the new address. The stored
//     hash is over the link's secret AND the new address, so a link can't be
//     pointed at another address;
//   - a link lasts kLinkTtlHours and a new request replaces it. Wrong links
//     are not counted: the confirmation endpoint is public, and a cap anyone
//     could reach would let a stranger spend the member's link. The 32-byte
//     secret is what stops guessing.
class EmailChangeHelper {
public:
    static constexpr int64_t kLinkTtlHours = 24;

    EmailChangeHelper(DatabaseHelper databaseHelper);
    EmailChangeHelper(const EmailChangeHelper&) = default;
    EmailChangeHelper& operator=(const EmailChangeHelper&) = default;
    ~EmailChangeHelper() = default;

    // Asks to move the verified person `personId` to `newEmail`. On Mailed,
    // the confirmation mail is QUEUED on the ThreadPool (the queued task
    // never touches the database, so the caller may still run SQL); a null
    // `mail` stores the link and sends nothing. Throws when the person isn't
    // a verified account.
    //
    // The password is limited as at sign-in, with the same counts: a wrong one
    // is a failed sign-in from `clientIp` ("" skips the per-IP count) and can
    // lock the account; a missing one is refused but is no guess, so it isn't
    // counted. Each mail counts towards the caps on confirmation mails. The
    // counts are written in `transaction`: commit it whatever the outcome, and
    // before anything that could fail, or a mail or a guess goes uncounted.
    EmailChangeRequestOutcome RequestChange(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        ::Mail::MailHelperPtr mail,
        int64_t personId,
        std::string_view currentPassword,
        std::string_view newEmail,
        std::string_view clientIp = {});

    // The address the person's pending change waits on, for the account page
    // to show; "" when there is none (or it has expired).
    std::string GetPendingEmail(Transaction& transaction, int64_t personId);

    // Follows a link: `email` is the account's address now, `newEmail` and
    // `secret` the rest of the link. On Changed, people.email is the new
    // address and the notice to the old one is QUEUED, as above.
    EmailChangeConfirmResult ConfirmChange(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        ::Mail::MailHelperPtr mail,
        std::string_view email,
        std::string_view newEmail,
        std::string_view secret);

    // The hash a link is stored under: over the secret's bytes, a zero byte
    // and the normalized new address. "" when `secret` isn't valid base64 (a
    // stored hash is never empty, so "" can't match).
    static std::string HashLink(std::string_view secret, std::string_view newEmail);

    // True for an address we can mail and show in a mail without escaping:
    // one "@", a local part and a dotted domain, at most 254 characters, and
    // nothing outside the characters addresses ordinarily use.
    static bool IsUsableAddress(std::string_view email);

private:
    DatabaseHelper databaseHelper_;
    TableHelpers::People people_;
    TableHelpers::EmailVerifications pendingChanges_;
};

}  // namespace Auth
