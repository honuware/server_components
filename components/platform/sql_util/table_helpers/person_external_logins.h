#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// VAMP Phase 22.1: CRUD for linked Google and Microsoft sign-ins
// (db_schema/person_external_logins.h). Which sign-in may link to which
// account, and what a link lets someone do, is Auth::ExternalLoginLinker's;
// this class only reads and writes rows.
class PersonExternalLogins {
public:
    PersonExternalLogins(DatabaseHelper databaseHelper);
    PersonExternalLogins(const PersonExternalLogins&) = default;
    PersonExternalLogins& operator=(const PersonExternalLogins&) = default;
    ~PersonExternalLogins() = default;

    // Links the provider's account to the person and returns the new row's id.
    // Throws when that provider account is already linked to someone (the
    // table's unique constraint).
    int64_t AddLink(
        Transaction& transaction,
        int64_t personId,
        std::string_view provider,
        std::string_view subject,
        std::string_view email);

    // The link for a provider's account, or an empty table.
    KeyValueTable FindBySubject(
        Transaction& transaction,
        std::string_view provider,
        std::string_view subject) const;

    // A person's links, oldest first.
    KeyValueTableArray ListForPerson(
        Transaction& transaction,
        int64_t personId) const;

    int64_t CountForPerson(Transaction& transaction, int64_t personId) const;

    // Stamps a sign-in on the link and keeps the address the provider gave
    // this time.
    void RecordUse(
        Transaction& transaction,
        int64_t linkId,
        std::string_view email);

    // Removes one of the person's links. Returns false when the person has no
    // such link (a link is only ever removed by its own owner).
    bool RemoveForPerson(
        Transaction& transaction,
        int64_t personId,
        int64_t linkId);

    // Removes every link the person has, and returns how many there were.
    int64_t RemoveAllForPerson(Transaction& transaction, int64_t personId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
