#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `live_signals` (db_schema/live_signals.h). Who may read and send what
// belongs to Live::LiveSignalService.
class LiveSignals {
public:
    explicit LiveSignals(DatabaseHelper databaseHelper);

    // Adds a message and returns its ID.
    int64_t AddSignal(Transaction& transaction, const KeyValueTable& row);
    // The session's messages to `recipient` with an ID over `afterId`, oldest first,
    // at most `limit`. With a participant, only the ones about that guest. One
    // older than `maxAgeUs` is never returned, cleaned up yet or not.
    KeyValueTableArray ListAfter(
        Transaction& transaction, int64_t sessionId, std::optional<int64_t> participantId,
        std::string_view recipient, int64_t afterId, int64_t maxAgeUs, int64_t limit) const;
    int64_t CountForParticipant(Transaction& transaction, int64_t participantId) const;
    // What the two parties sent each other about this guest, both ways.
    void DeleteBetween(
        Transaction& transaction, int64_t participantId,
        std::string_view oneParty, std::string_view otherParty);
    void DeleteForParticipant(Transaction& transaction, int64_t participantId);
    void DeleteForSession(Transaction& transaction, int64_t sessionId);
    // Returns how many went. Never waits: one that somebody else is deleting is
    // left to them.
    int64_t DeleteOlderThan(Transaction& transaction, int64_t ageUs);

private:
    DatabaseHelper databaseHelper_;
};

// CRUD for `live_guest_view_keys`. A key's hash is written and looked up, and never
// read back.
class LiveGuestViewKeys {
public:
    explicit LiveGuestViewKeys(DatabaseHelper databaseHelper);

    int64_t AddKey(
        Transaction& transaction, int64_t participantId, std::string_view keyHash,
        int64_t createdByPersonId);
    // id, participant_id, revoked_at, or an empty table.
    KeyValueTable FindByHash(Transaction& transaction, std::string_view keyHash) const;
    void RevokeForParticipant(Transaction& transaction, int64_t participantId);
    void RevokeForSession(Transaction& transaction, int64_t sessionId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
