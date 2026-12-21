#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// What a code carries from the shared sign-in address to the studio's site.
struct ExternalLoginCodeIdentity {
    std::string provider;
    std::string subject;
    std::string email;
    // The provider vouched for the address (never true for Microsoft).
    bool emailVerified = false;
    std::string firstName;
    std::string lastName;
};

// VAMP Phase 22.1: CRUD for the one-time sign-in codes
// (db_schema/external_login_codes.h). How a code is made and hashed is
// Auth::ExternalSignInHelper's; what a person may do with it is
// Auth::ExternalLoginLinker's.
class ExternalLoginCodes {
public:
    ExternalLoginCodes(DatabaseHelper databaseHelper);
    ExternalLoginCodes(const ExternalLoginCodes&) = default;
    ExternalLoginCodes& operator=(const ExternalLoginCodes&) = default;
    ~ExternalLoginCodes() = default;

    // Stores a code (by its hash) that lasts until `expiresUs`, for `siteKey`
    // only. Also deletes codes that ran out more than a day ago. Returns the
    // new row's id.
    int64_t AddCode(
        Transaction& transaction,
        std::string_view codeHash,
        const ExternalLoginCodeIdentity& identity,
        std::string_view siteKey,
        int64_t expiresUs);

    // The code's row when it is live: not used, not expired (by now_us()) and
    // made for `siteKey`. Otherwise an empty table, whichever of those it is,
    // so a caller can't tell a used code from an unknown one.
    KeyValueTable FindLive(
        Transaction& transaction,
        std::string_view codeHash,
        std::string_view siteKey) const;

    // Uses the code up. One conditional UPDATE, so two requests racing to use
    // it can't both win: true for exactly one of them.
    bool Consume(Transaction& transaction, int64_t codeId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
