#pragma once

#include <cstdint>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `live_participants` (db_schema/live_participants.h). Which moves are
// allowed belongs to Live::ParticipationService. Every row read here also has the
// person's first_name and last_name.
class LiveParticipants {
public:
    explicit LiveParticipants(DatabaseHelper databaseHelper);

    // Adds a request and returns its ID.
    int64_t AddParticipant(Transaction& transaction, const KeyValueTable& row);
    // The row, or an empty table.
    KeyValueTable GetParticipant(Transaction& transaction, int64_t participantId) const;
    // The person's newest row in the session, open or over, or an empty table. An
    // open one is always the newest.
    KeyValueTable FindLatest(Transaction& transaction, int64_t sessionId, int64_t personId) const;
    // The one row, in whichever session that isn't over, in which the person is
    // invited or on stage; the newest of several, or an empty table.
    KeyValueTable FindWithAHost(Transaction& transaction, int64_t personId) const;
    // A session's, in the order they asked.
    KeyValueTableArray ListForSession(Transaction& transaction, int64_t sessionId) const;
    // Sets the status with what goes with it: is_open, and the time of the move
    // (invited_at, on_stage_at or closed_at). False when there's no such row.
    bool SetStatus(Transaction& transaction, int64_t participantId, std::string_view status);
    // How many are invited or on stage.
    int64_t CountWithTheHost(Transaction& transaction, int64_t sessionId) const;
    // Everyone whose request is open has left.
    void CloseAll(Transaction& transaction, int64_t sessionId);
    bool DeleteParticipant(Transaction& transaction, int64_t participantId);

    // Counts one message to or from the participant and returns how many that
    // makes in the current minute.
    int64_t CountSignal(Transaction& transaction, int64_t participantId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
