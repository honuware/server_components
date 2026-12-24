#include "sql_util/table_helpers/live_signals.h"

#include <string>

#include "db_schema/live_signals.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

LiveSignals::LiveSignals(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t LiveSignals::AddSignal(Transaction& transaction, const KeyValueTable& row) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kLiveSignalsTable, row);
}

KeyValueTableArray LiveSignals::ListAfter(
    Transaction& transaction, int64_t sessionId, std::optional<int64_t> participantId,
    std::string_view recipient, int64_t afterId, int64_t maxAgeUs, int64_t limit) const {
    ExecParamsHelper params;
    std::string sql =
        "SELECT id, live_session_id, participant_id, sender, recipient, kind, body, created_at "
        "FROM live_signals WHERE live_session_id = "
        + params.AddParam(StringFromInt(sessionId)) + "::bigint";
    sql += " AND recipient = " + params.AddParam(recipient);
    sql += " AND id > " + params.AddParam(StringFromInt(afterId)) + "::bigint";
    sql += " AND created_at > now_us() - " + params.AddParam(StringFromInt(maxAgeUs)) + "::bigint";
    if (participantId.has_value()) {
        sql += " AND participant_id = " + params.AddParam(StringFromInt(*participantId)) + "::bigint";
    }
    sql += " ORDER BY id LIMIT " + params.AddParam(StringFromInt(limit)) + "::bigint";
    return transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params);
}

int64_t LiveSignals::CountForParticipant(Transaction& transaction, int64_t participantId) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM live_signals WHERE participant_id = $1::bigint",
        StringFromInt(participantId)));
}

void LiveSignals::DeleteBetween(
    Transaction& transaction, int64_t participantId,
    std::string_view oneParty, std::string_view otherParty) {
    transaction.RunSqlStatement(
        "DELETE FROM live_signals WHERE participant_id = $1::bigint "
        "AND ((sender = $2 AND recipient = $3) OR (sender = $3 AND recipient = $2))",
        StringFromInt(participantId), std::string(oneParty), std::string(otherParty));
}

void LiveSignals::DeleteForParticipant(Transaction& transaction, int64_t participantId) {
    transaction.RunSqlStatement(
        "DELETE FROM live_signals WHERE participant_id = $1::bigint", StringFromInt(participantId));
}

void LiveSignals::DeleteForSession(Transaction& transaction, int64_t sessionId) {
    transaction.RunSqlStatement(
        "DELETE FROM live_signals WHERE live_session_id = $1::bigint", StringFromInt(sessionId));
}

int64_t LiveSignals::DeleteOlderThan(Transaction& transaction, int64_t ageUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "WITH deleted AS (DELETE FROM live_signals WHERE id IN ("
        "SELECT id FROM live_signals WHERE created_at <= now_us() - $1::bigint "
        "FOR UPDATE SKIP LOCKED) RETURNING 1) SELECT count(*) FROM deleted",
        StringFromInt(ageUs)));
}

LiveGuestViewKeys::LiveGuestViewKeys(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t LiveGuestViewKeys::AddKey(
    Transaction& transaction, int64_t participantId, std::string_view keyHash,
    int64_t createdByPersonId) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kLiveGuestViewKeysTable, {
            { std::string(DbSchema::kLiveGuestViewKeysParticipantId), StringFromInt(participantId) },
            { std::string(DbSchema::kLiveGuestViewKeysKeyHash), std::string(keyHash) },
            { std::string(DbSchema::kLiveGuestViewKeysCreatedByPersonId),
              StringFromInt(createdByPersonId) },
        });
}

KeyValueTable LiveGuestViewKeys::FindByHash(
    Transaction& transaction, std::string_view keyHash) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, participant_id, revoked_at FROM live_guest_view_keys WHERE key_hash = $1",
        std::string(keyHash));
    return rows.empty() ? KeyValueTable() : rows[0];
}

void LiveGuestViewKeys::RevokeForParticipant(Transaction& transaction, int64_t participantId) {
    transaction.RunSqlStatement(
        "UPDATE live_guest_view_keys SET revoked_at = now_us() "
        "WHERE participant_id = $1::bigint AND revoked_at IS NULL",
        StringFromInt(participantId));
}

void LiveGuestViewKeys::RevokeForSession(Transaction& transaction, int64_t sessionId) {
    transaction.RunSqlStatement(
        "UPDATE live_guest_view_keys SET revoked_at = now_us() WHERE revoked_at IS NULL "
        "AND participant_id IN (SELECT id FROM live_participants WHERE live_session_id = $1::bigint)",
        StringFromInt(sessionId));
}

}  // namespace TableHelpers
