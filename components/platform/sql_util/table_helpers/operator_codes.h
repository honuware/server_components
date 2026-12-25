#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"

namespace TableHelpers {

struct OperatorCodeRow {
    int64_t personId = 0;
    std::string secret;   // encrypted
    std::optional<int64_t> confirmedUs;
    int64_t lastUsedStep = 0;
    std::vector<std::string> recoveryCodeHashes;
    int64_t failedChecks = 0;
    std::optional<int64_t> lockedUntilUs;
};

// The control database's `operator_codes` and `operator_sessions`
// (db_schema/operator_codes.h). What a code means is Console::OperatorCodes'
// business; this only reads and writes the rows.
class OperatorCodes {
public:
    std::optional<OperatorCodeRow> Lookup(Transaction& transaction, int64_t personId) const;
    // The same, holding the row until the transaction ends, so that two checks at
    // once can't both use a code or both miss the count of wrong ones.
    std::optional<OperatorCodeRow> LookupForUpdate(
        Transaction& transaction, int64_t personId) const;

    // Gives the person a new key to confirm. False, and nothing changes, when they
    // have a confirmed one. A lock on their checks stays.
    bool SetUnconfirmedSecret(
        Transaction& transaction, int64_t personId, std::string_view encryptedSecret);

    // Writes every column but the secret.
    void Save(Transaction& transaction, const OperatorCodeRow& row);

    // Removes the person's code and closes the console for all their sessions.
    // Whether there was one.
    bool Delete(Transaction& transaction, int64_t personId);

    // Opens the console for a session until then. Rows that have run out go.
    void OpenSession(Transaction& transaction, std::string_view sessionHash,
        int64_t personId, int64_t expiresUs);

    // Until when it's open for this person's session; std::nullopt when it isn't.
    std::optional<int64_t> SessionOpenUntil(
        Transaction& transaction, std::string_view sessionHash, int64_t personId) const;
};

}  // namespace TableHelpers
