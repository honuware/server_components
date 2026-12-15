#include "work_items.h"

#include <string>

#include "db_schema/work_items.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

// One statement, so two runs starting the same key at once can't both win:
// the unique (kind, item_key) constraint makes the second INSERT a conflict,
// and the conflict's UPDATE happens only when the WHERE allows a takeover.
// RETURNING gives back no row when it doesn't.
constexpr std::string_view kSqlStartOrTakeOver =
    "INSERT INTO work_items (kind, item_key, payload, sequence_id, status, deadline_us) "
    "VALUES ($1, $2, $3, 1, $4, now_us() + $5) "
    "ON CONFLICT (kind, item_key) DO UPDATE SET "
    "payload = EXCLUDED.payload, "
    "sequence_id = work_items.sequence_id + 1, "
    "status = EXCLUDED.status, "
    "created_us = now_us(), "
    "deadline_us = EXCLUDED.deadline_us "
    "WHERE work_items.deadline_us < now_us() OR work_items.status = $6 "
    "RETURNING *";

constexpr std::string_view kSqlDeleteIfCurrent =
    "DELETE FROM work_items "
    "WHERE id = $1 AND sequence_id = $2 AND status = $3 AND deadline_us >= now_us() "
    "RETURNING id";

constexpr std::string_view kSqlSetCancelled =
    "UPDATE work_items SET status = $2 WHERE id = $1 RETURNING id";

constexpr std::string_view kSqlDeleteExpired =
    "DELETE FROM work_items WHERE deadline_us < $1 RETURNING id";

constexpr std::string_view kSqlGetWorkItemsByKind =
    "SELECT * FROM work_items WHERE kind = $1 ORDER BY created_us ASC, id ASC";

}  // namespace

WorkItems::WorkItems(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

KeyValueTable WorkItems::StartOrTakeOver(
    Transaction& transaction,
    std::string_view kind,
    std::string_view itemKey,
    std::string_view payload,
    int64_t timeoutUs) {
    KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSqlStartOrTakeOver),
        std::string(kind), std::string(itemKey), std::string(payload),
        std::string(DbSchema::kWorkItemsStatusRunning), StringFromInt(timeoutUs),
        std::string(DbSchema::kWorkItemsStatusCancelled));
    return rows.empty() ? KeyValueTable{} : rows.front();
}

bool WorkItems::DeleteIfCurrent(Transaction& transaction, int64_t id, int64_t sequenceId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
                std::string(kSqlDeleteIfCurrent),
                StringFromInt(id), StringFromInt(sequenceId),
                std::string(DbSchema::kWorkItemsStatusRunning))
                .empty();
}

bool WorkItems::SetCancelled(Transaction& transaction, int64_t id) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
                std::string(kSqlSetCancelled),
                StringFromInt(id), std::string(DbSchema::kWorkItemsStatusCancelled))
                .empty();
}

int64_t WorkItems::DeleteExpired(Transaction& transaction, int64_t currentTimeUs) {
    return static_cast<int64_t>(transaction.RunSqlStatementReturningKeyValueTableArray(
                                    std::string(kSqlDeleteExpired),
                                    StringFromInt(currentTimeUs))
                                    .size());
}

KeyValueTable WorkItems::GetWorkItem(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction,
        databaseHelper_,
        DbSchema::kWorkItemsTable,
        DbSchema::kWorkItemsId,
        StringFromInt(id));
}

KeyValueTableArray WorkItems::GetWorkItemsByKind(
    Transaction& transaction, std::string_view kind) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSqlGetWorkItemsByKind), std::string(kind));
}

}  // namespace TableHelpers
