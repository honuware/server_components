#include "sql_util/table_helpers/live_sessions.h"

#include <string>

#include "db_schema/live_sessions.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSelect =
    "SELECT id, title, description, scheduled_start_at, status, provider, broadcast_id, "
    "visibility, video_id, started_at, ended_at, created_at, updated_at FROM live_sessions ";

KeyValueTable FirstOrEmpty(const KeyValueTableArray& rows) {
    return rows.empty() ? KeyValueTable() : rows[0];
}

// The nullable columns, which are written as text everywhere else.
bool IsNullableNumber(const std::string& column) {
    return column == DbSchema::kLiveSessionsVideoId || column == DbSchema::kLiveSessionsStartedAt
        || column == DbSchema::kLiveSessionsEndedAt;
}

}  // namespace

LiveSessions::LiveSessions(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t LiveSessions::AddSession(Transaction& transaction, const KeyValueTable& row) {
    KeyValueTable known;
    for (const auto& [column, value] : row) {
        if (!value.empty() || !IsNullableNumber(column)) {
            known[column] = value;
        }
    }
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kLiveSessionsTable, known);
}

KeyValueTable LiveSessions::GetSession(Transaction& transaction, int64_t sessionId) const {
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "WHERE id = $1::bigint", StringFromInt(sessionId)));
}

KeyValueTable LiveSessions::LockSession(Transaction& transaction, int64_t sessionId) {
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "WHERE id = $1::bigint FOR UPDATE", StringFromInt(sessionId)));
}

bool LiveSessions::UpdateSession(
    Transaction& transaction, int64_t sessionId, const KeyValueTable& changes) {
    if (GetSession(transaction, sessionId).empty()) {
        return false;
    }
    KeyValueTable row;
    for (const auto& [column, value] : changes) {
        if (value.empty() && IsNullableNumber(column)) {
            // The column is one of the three above, never the caller's text.
            transaction.RunSqlStatement(
                "UPDATE live_sessions SET " + column + " = NULL WHERE id = $1::bigint",
                StringFromInt(sessionId));
        } else {
            row[column] = value;
        }
    }
    // Read first and passed as a value; see Videos::UpdateVideo.
    row[std::string(DbSchema::kLiveSessionsUpdatedAt)] =
        transaction.RunSqlStatementReturningOneValue("SELECT now_us()");
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kLiveSessionsTable,
        DbSchema::kLiveSessionsId, StringFromInt(sessionId), row);
    return true;
}

bool LiveSessions::DeleteSession(Transaction& transaction, int64_t sessionId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM live_sessions WHERE id = $1::bigint RETURNING id",
        StringFromInt(sessionId)).empty();
}

KeyValueTableArray LiveSessions::ListUpcomingAndLive(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "WHERE status = 'live' OR (status = 'scheduled' "
            "AND scheduled_start_at > now_us() - 86400000000) "
            "ORDER BY (status = 'live') DESC, scheduled_start_at, id");
}

KeyValueTableArray LiveSessions::ListAll(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "ORDER BY scheduled_start_at DESC, id DESC");
}

void LiveSessions::ReplacePermissions(
    Transaction& transaction, int64_t sessionId, const std::vector<int64_t>& permissionIds) {
    transaction.RunSqlStatement(
        "DELETE FROM live_session_permissions WHERE live_session_id = $1::bigint",
        StringFromInt(sessionId));
    for (int64_t permissionId : permissionIds) {
        transaction.RunSqlStatement(
            "INSERT INTO live_session_permissions (live_session_id, permission_id) "
            "VALUES ($1::bigint, $2::bigint) ON CONFLICT DO NOTHING",
            StringFromInt(sessionId), StringFromInt(permissionId));
    }
}

KeyValueTableArray LiveSessions::ListPermissions(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT live_session_id, permission_id FROM live_session_permissions "
        "ORDER BY live_session_id, permission_id");
}

std::vector<int64_t> LiveSessions::PermissionIds(Transaction& transaction, int64_t sessionId) const {
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT permission_id FROM live_session_permissions "
             "WHERE live_session_id = $1::bigint ORDER BY permission_id",
             StringFromInt(sessionId))) {
        ids.push_back(std::stoll(row.at("permission_id")));
    }
    return ids;
}

}  // namespace TableHelpers
