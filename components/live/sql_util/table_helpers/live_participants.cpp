#include "sql_util/table_helpers/live_participants.h"

#include <string>

#include "db_schema/live_participants.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSelect =
    "SELECT p.id, p.live_session_id, p.person_id, p.status, p.agreed_to_recording, "
    "p.agreed_to_being_shown, p.confirmed_adult, p.consented_at, p.consent_version, "
    "p.requested_at, p.invited_at, p.on_stage_at, p.closed_at, who.first_name, who.last_name "
    "FROM live_participants p JOIN people who ON who.id = p.person_id ";

KeyValueTable FirstOrEmpty(const KeyValueTableArray& rows) {
    return rows.empty() ? KeyValueTable() : rows[0];
}

}  // namespace

LiveParticipants::LiveParticipants(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t LiveParticipants::AddParticipant(Transaction& transaction, const KeyValueTable& row) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kLiveParticipantsTable, row);
}

KeyValueTable LiveParticipants::GetParticipant(
    Transaction& transaction, int64_t participantId) const {
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "WHERE p.id = $1::bigint", StringFromInt(participantId)));
}

KeyValueTable LiveParticipants::FindLatest(
    Transaction& transaction, int64_t sessionId, int64_t personId) const {
    // Open first, not only newest: merging two accounts can leave an older open one.
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "WHERE p.live_session_id = $1::bigint AND p.person_id = $2::bigint "
            "ORDER BY p.is_open NULLS LAST, p.id DESC LIMIT 1",
        StringFromInt(sessionId), StringFromInt(personId)));
}

KeyValueTable LiveParticipants::FindWithAHost(Transaction& transaction, int64_t personId) const {
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "JOIN live_sessions s ON s.id = p.live_session_id "
            "WHERE p.person_id = $1::bigint AND p.status IN ('invited', 'on_stage') "
            "AND s.status IN ('scheduled', 'live') ORDER BY p.id DESC LIMIT 1",
        StringFromInt(personId)));
}

KeyValueTableArray LiveParticipants::ListForSession(
    Transaction& transaction, int64_t sessionId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelect) + "WHERE p.live_session_id = $1::bigint ORDER BY p.requested_at, p.id",
        StringFromInt(sessionId));
}

bool LiveParticipants::SetStatus(
    Transaction& transaction, int64_t participantId, std::string_view status) {
    const bool isOpen = status == DbSchema::kParticipantRequested
        || status == DbSchema::kParticipantInvited || status == DbSchema::kParticipantOnStage;
    std::string time;
    if (status == DbSchema::kParticipantInvited) {
        time = ", invited_at = now_us()";
    } else if (status == DbSchema::kParticipantOnStage) {
        time = ", on_stage_at = now_us()";
    } else if (!isOpen) {
        time = ", closed_at = now_us()";
    }
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE live_participants SET status = $2, is_open = "
            + std::string(isOpen ? "TRUE" : "NULL") + time + " WHERE id = $1::bigint RETURNING id",
        StringFromInt(participantId), std::string(status)).empty();
}

int64_t LiveParticipants::CountWithTheHost(Transaction& transaction, int64_t sessionId) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM live_participants WHERE live_session_id = $1::bigint "
        "AND status IN ('invited', 'on_stage')",
        StringFromInt(sessionId)));
}

void LiveParticipants::CloseAll(Transaction& transaction, int64_t sessionId) {
    transaction.RunSqlStatement(
        "UPDATE live_participants SET status = 'left', is_open = NULL, closed_at = now_us() "
        "WHERE live_session_id = $1::bigint AND is_open",
        StringFromInt(sessionId));
}

bool LiveParticipants::DeleteParticipant(Transaction& transaction, int64_t participantId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM live_participants WHERE id = $1::bigint RETURNING id",
        StringFromInt(participantId)).empty();
}

int64_t LiveParticipants::CountSignal(Transaction& transaction, int64_t participantId) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "UPDATE live_participants SET "
        "signal_count = CASE WHEN signal_minute_at > now_us() - 60000000 "
        "THEN signal_count + 1 ELSE 1 END, "
        "signal_minute_at = CASE WHEN signal_minute_at > now_us() - 60000000 "
        "THEN signal_minute_at ELSE now_us() END "
        "WHERE id = $1::bigint RETURNING signal_count",
        StringFromInt(participantId)));
}

}  // namespace TableHelpers
