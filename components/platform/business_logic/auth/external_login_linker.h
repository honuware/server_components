#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/table_helpers/external_login_codes.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "util/mail/mail_helper.h"
#include "util/secrets/secrets_helper.h"

namespace Auth {

// How a sign-in through Google or Microsoft ended.
enum class ExternalSignInOutcome {
    // The person is signed in: the link exists and the caller may start a session.
    SignedIn,
    // A Microsoft address (or a Google one Google didn't vouch for) matches an
    // existing account. Nothing is linked and the code stays good: ask for
    // that account's password and call Finish again with it.
    PasswordRequired,
    // No account has the address. Nothing is created and the code stays good:
    // ask for a name (first_name and last_name are filled with what the
    // provider gave) and call Finish again with it.
    NameRequired,
    // A new account was made and the link saved, but its address isn't
    // verified, so there is no session: a verification email was sent. Once it
    // is followed the link is gone, because whoever made it may not own the
    // address: the owner sets a password with Forgot password, and a sign-in
    // through the provider then links again after that password.
    VerifyEmail,
    // The password was wrong (or the account is locked), the account may not
    // sign in, or the provider gave no usable address (none, or a reserved one:
    // TableHelpers::IsReservedEmailAddress). One answer for all of them, so it
    // tells nothing about which.
    Refused,
    // No such code: unknown, used, expired, or made for another site.
    InvalidCode,
};

enum class RemoveLinkOutcome {
    Removed,
    // The person has no such link.
    NotFound,
    // It is their last way in: no password and no other link.
    LastWayIn,
};

struct ExternalSignInRequest {
    // The one-time code the studio's page was sent.
    std::string code;
    // The studio's own site, which the code must have been made for.
    std::string siteKey;
    // The value of the browser's binding cookie (empty when it has none): the
    // code works only alongside the value its sign-in was started with.
    std::string browserBinding;
    // The password step, for an existing account (PasswordRequired).
    std::string password;
    // The name step, for a new account (NameRequired).
    std::string firstName;
    std::string lastName;
};

struct ExternalSignInResult {
    ExternalSignInOutcome outcome = ExternalSignInOutcome::InvalidCode;
    int64_t personId = 0;
    std::string email;
    std::string provider;
    // For NameRequired: what the provider gave, to prefill the form.
    std::string firstName;
    std::string lastName;
    // True when this sign-in made the account (SignedIn or VerifyEmail).
    bool newAccount = false;
    // True when this sign-in saved a new link to an existing or new account.
    bool linkedNow = false;
};

// The browser a sign-in was started in. A one-time code must work only there:
// otherwise whoever started a sign-in can send its code to someone else as a
// link, and the code's identity is linked to (or signed into) the account of
// whoever opens it. So before the person is sent to the shared address, the
// studio puts a random value in an HttpOnly cookie on its own address
// (NewBrowserBinding), and only the value's hash goes to the shared address,
// which carries it through its state cookie and stores the code under the
// code and the hash together. The studio's finish hashes its own cookie's
// value to find the code: from another browser there is no such code.
//
// The value and its hash are both 32 bytes, base64url: 43 characters.
std::string NewBrowserBinding();
bool IsWellFormedBrowserBinding(std::string_view text);
std::string HashBrowserBinding(std::string_view binding);

// The hash a code is stored under (external_login_codes.code_hash), from the
// code and the hash of the browser binding it was started with: the shared
// sign-in address stores it, and Finish looks it up by it.
std::string HashExternalLoginCode(std::string_view code, std::string_view browserBindingHash);

// An app's say over who may sign in at all: a deactivated account, say. True
// means the person may. Null means everyone may.
using ExternalSignInPersonGuard =
    std::function<bool(Transaction& transaction, int64_t personId)>;

// VAMP Phase 22.4: decides which account a verified provider identity signs
// into, and links it.
//
// THE RULE THIS CLASS EXISTS TO KEEP: an existing account is signed into on a
// matching email alone ONLY when the provider vouched for that email, and only
// Google's token can say so. Microsoft's email claim can be set by a tenant's
// own admin to any address, so a Microsoft sign-in whose address matches an
// account is never signed in on the address: it asks for the account's
// password, once, and saves the link only after that password is right.
class ExternalLoginLinker {
public:
    ExternalLoginLinker(DatabaseHelper databaseHelper);
    ExternalLoginLinker(const ExternalLoginLinker&) = default;
    ExternalLoginLinker& operator=(const ExternalLoginLinker&) = default;
    ~ExternalLoginLinker() = default;

    // Finishes a sign-in from its one-time code. All in the caller's
    // transaction. `mail` may be null (the verification mail is then not sent).
    // A code with no browser binding, or another browser's, is InvalidCode,
    // before anything else is looked at.
    ExternalSignInResult Finish(
        Transaction& transaction,
        Secrets::SecretsHelperPtr secrets,
        ::Mail::MailHelperPtr mail,
        const ExternalSignInRequest& request,
        const ExternalSignInPersonGuard& guard = nullptr);

    // Whether the person has a password they can sign in with (accounts made
    // by a provider sign-in have none until they use Forgot password).
    bool HasPassword(Transaction& transaction, int64_t personId) const;

    // Removes one of the person's links, unless it is their last way in: no
    // password and no other link. Nothing is removed in that case.
    RemoveLinkOutcome RemoveLink(
        Transaction& transaction,
        int64_t personId,
        int64_t linkId);

private:
    DatabaseHelper databaseHelper_;
    TableHelpers::People people_;
    TableHelpers::PersonExternalLogins logins_;
    TableHelpers::ExternalLoginCodes codes_;
};

}  // namespace Auth
