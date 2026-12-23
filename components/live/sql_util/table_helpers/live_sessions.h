#pragma once

#include <cstdint>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `live_sessions` and the permissions that open one
// (db_schema/live_sessions.h). What a valid session is, how its status moves and
// who may watch belong to Live::LiveSessionService.
class LiveSessions {
public:
    explicit LiveSessions(DatabaseHelper databaseHelper);

    // Adds a session and returns its ID. An empty number is left null.
    int64_t AddSession(Transaction& transaction, const KeyValueTable& row);
    // The row, or an empty table.
    KeyValueTable GetSession(Transaction& transaction, int64_t sessionId) const;
    // The same, and until the transaction ends no other one can lock or change it.
    // Everything that changes a session, its guests or their messages starts with
    // this, so it all happens one at a time.
    KeyValueTable LockSession(Transaction& transaction, int64_t sessionId);
    // Changes the columns given (an empty number becomes null) and stamps
    // updated_at. False when there's no such session.
    bool UpdateSession(Transaction& transaction, int64_t sessionId, const KeyValueTable& changes);
    // Deletes it with its permissions, guests and messages. False when there's no
    // such session.
    bool DeleteSession(Transaction& transaction, int64_t sessionId);

    // Live ones and then scheduled ones, soonest first. A scheduled one more than a
    // day late isn't upcoming any more: nobody started it or called it off.
    KeyValueTableArray ListUpcomingAndLive(Transaction& transaction) const;
    // Every session, latest start first.
    KeyValueTableArray ListAll(Transaction& transaction) const;

    // Puts these in place of the permissions the session has.
    void ReplacePermissions(
        Transaction& transaction, int64_t sessionId, const std::vector<int64_t>& permissionIds);
    // live_session_id and permission_id, for every session.
    KeyValueTableArray ListPermissions(Transaction& transaction) const;
    std::vector<int64_t> PermissionIds(Transaction& transaction, int64_t sessionId) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
