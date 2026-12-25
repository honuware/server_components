#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"

namespace TableHelpers {

struct SupportSignInRow {
    int64_t id = 0;
    int64_t tenantId = 0;
    int64_t operatorPersonId = 0;
    std::string operatorName;
    std::string reason;
    int64_t expiresUs = 0;
    std::optional<int64_t> usedUs;
};

struct SupportVisitRow {
    int64_t signInId = 0;
    int64_t operatorPersonId = 0;
    std::string operatorName;
    std::string reason;
    int64_t startedUs = 0;
    // When it was signed out of, or when it runs or ran out.
    int64_t endedUs = 0;
    bool signedOut = false;
};

// The control database's `support_sign_ins` and `support_events`
// (db_schema/support_access.h).
class SupportAccess {
public:
    // Adds a link's row, good for `lifetimeUs`, and returns when it expires.
    int64_t AddSignIn(Transaction& transaction, std::string_view tokenHash,
        const SupportSignInRow& row, int64_t lifetimeUs);

    // The row of a token, held until the transaction ends, so of two that present
    // it at once the second finds it used.
    std::optional<SupportSignInRow> LookupForUpdate(
        Transaction& transaction, std::string_view tokenHash) const;

    // Marks the token used, with the session it became; an empty hash for none.
    void MarkUsed(Transaction& transaction, int64_t id, std::string_view sessionHash);

    // The sign-in a client site's session came from. Only that site's own.
    std::optional<SupportSignInRow> LookupBySession(
        Transaction& transaction, int64_t tenantId, std::string_view sessionHash) const;

    void AddStarted(Transaction& transaction, const SupportSignInRow& signIn, int64_t untilUs);
    // Once: a session already ended stays as it was.
    void AddEnded(Transaction& transaction, const SupportSignInRow& signIn);

    // A site's visits, newest first.
    std::vector<SupportVisitRow> ListVisits(
        Transaction& transaction, int64_t tenantId, int64_t limit = 100) const;
};

}  // namespace TableHelpers
