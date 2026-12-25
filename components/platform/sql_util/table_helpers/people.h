#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// An account's email address as it is stored and looked up: no spaces around
// it, lower-cased. people.email is CITEXT, so lookups ignore capitals anyway;
// this keeps what's stored (and shown, and mailed to) in one form (Beta
// feedback 4.8, OQ-57).
std::string NormalizePersonEmail(std::string_view email);

// VAMP parity Phase 25: a person without a sign-in (a child, say, whom a
// guardian books for) is an ordinary people row whose address is a placeholder
// at this domain. No mail reaches it and nobody can sign in with it.
inline constexpr std::string_view kNoSignInEmailDomain = "no-sign-in.invalid";

// The placeholder address of the person with this id.
std::string NoSignInEmail(int64_t personId);

// True for an address at kNoSignInEmailDomain: its person has no sign-in.
bool IsNoSignInEmail(std::string_view email);

// True for an address no account may be made at or changed to: any whose domain
// ends in `.invalid`, which covers people without a sign-in and merged-away
// accounts.
bool IsReservedEmailAddress(std::string_view email);

// The one person the platform's operators are while they have a client's site open
// (business_logic/console/support_sign_in.h). Nobody signs in as them any other way:
// their address is at kNoSignInEmailDomain and their password hash verifies nothing.
inline constexpr std::string_view kSupportPersonEmail = "platform-support@no-sign-in.invalid";
inline constexpr std::string_view kSupportPersonFirstName = "Platform";
inline constexpr std::string_view kSupportPersonLastName = "support";

bool IsSupportPersonEmail(std::string_view email);

// "p.email <> '...'", for the WHERE of anything that lists, counts or reports on
// people, or mails them: support is on none of them. `emailColumn` is the query's
// own name for people.email.
std::string NotSupportPersonSql(std::string_view emailColumn);

class People
{
public:
    People(DatabaseHelper databaseHelper);
    People(const People&) = default;
    People& operator=(const People&) = default;
    ~People() = default;

    int64_t AddPerson(
        Transaction& transaction,
        std::string_view email,
        std::string_view firstName,
        std::string_view lastName,
        std::string_view passwordHash);
    // Adds a person who has no sign-in (IsNoSignInEmail) and returns their id.
    // Their password hash is one nothing verifies against. Their address counts
    // as verified, so searches that leave out unverified accounts find them.
    int64_t AddPersonWithoutSignIn(
        Transaction& transaction,
        std::string_view firstName,
        std::string_view lastName);
    // Makes sure there's a support person, as they should be whatever was done to
    // the row: named, verified, with a password hash nothing verifies against, no
    // lockout, and nothing left that signs in as them. Sessions from before the
    // first visit (support_session_started) end too. Returns their id.
    int64_t EnsureSupportPerson(Transaction& transaction);
    bool IsSupportPerson(Transaction& transaction, int64_t personId) const;
    // Everyone but the support person.
    KeyValueTableArray GetPeople(Transaction& transaction) const;
    KeyValueTable GetPersonById(Transaction& transaction, int64_t personId) const;
    KeyValueTable LookupPersonByEmail(
        Transaction& transaction,
        std::string_view email) const;
    std::string GetCreatedAt(
        Transaction& transaction,
        int64_t personId) const;
    void VerifyPersonEmail(
        Transaction& transaction, std::string_view email);
    void UpdatePerson(
        Transaction& transaction,
        int64_t personId,
        const KeyValueTable& keyValueTable);
    void UpdatePassword(
        Transaction& transaction,
        int64_t personId,
        std::string_view passwordHash);
    // Dedicated setter (like UpdatePassword): must_change_password is an
    // auth flag, deliberately NOT in UpdatePerson's profile-field allowlist.
    void SetMustChangePassword(
        Transaction& transaction,
        int64_t personId,
        bool mustChangePassword);
    // Zeroes failed_login_attempts and lifts any locked_until, as a
    // successful sign-in does. Finishing website Phase 11: a completed
    // password reset unlocks the account too.
    void ClearLoginLockout(Transaction& transaction, int64_t personId);
    // VAMP parity Phase 12: turns the account into one nobody can sign in to,
    // without deleting the row (a merged-away duplicate). Its email becomes
    // `replacementEmail` (which frees the address for the account that was kept),
    // its password hash becomes one nothing verifies against, and it is no longer
    // verified. Names and the rest are left as they were.
    void Deactivate(
        Transaction& transaction,
        int64_t personId,
        std::string_view replacementEmail);
    void DeletePerson(Transaction& transaction, int64_t personId);

private:
    DatabaseHelper databaseHelper_;
};

} // namespace TableHelpers

