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
    void DeletePerson(Transaction& transaction, int64_t personId);

private:
    DatabaseHelper databaseHelper_;
};

} // namespace TableHelpers

