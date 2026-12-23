#include "assistant_actions.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

// Each moves the row only from the state it must be in, in one statement: a
// double-pressed Confirm must run its action once.
constexpr std::string_view kSqlDecide =
    "UPDATE assistant_actions SET status = $2, decided_us = now_us() "
    "WHERE id = $1 AND status = $3 RETURNING id";

constexpr std::string_view kSqlSetResult =
    "UPDATE assistant_actions SET status = $2, result_json = $3 "
    "WHERE id = $1 AND status = $4 RETURNING id";

}  // namespace

AssistantActions::AssistantActions(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

int64_t AssistantActions::AddPendingAction(
    Transaction& transaction,
    int64_t conversationId,
    int64_t personId,
    std::string_view toolUseId,
    std::string_view toolName,
    std::string_view inputJson,
    std::string_view cardJson) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kAssistantActionsTable,
        {
            { std::string(DbSchema::kAssistantActionsConversationId), StringFromInt(conversationId) },
            { std::string(DbSchema::kAssistantActionsPersonId), StringFromInt(personId) },
            { std::string(DbSchema::kAssistantActionsToolUseId), std::string(toolUseId) },
            { std::string(DbSchema::kAssistantActionsToolName), std::string(toolName) },
            { std::string(DbSchema::kAssistantActionsInputJson), std::string(inputJson) },
            { std::string(DbSchema::kAssistantActionsCardJson), std::string(cardJson) },
            { std::string(DbSchema::kAssistantActionsStatus),
              std::string(DbSchema::kAssistantActionsStatusPending) },
        });
}

KeyValueTable AssistantActions::GetAction(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kAssistantActionsTable,
        DbSchema::kAssistantActionsId, StringFromInt(id));
}

KeyValueTableArray AssistantActions::GetPendingActions(
    Transaction& transaction, int64_t conversationId) const {
    return DbCrud::GetRowsByValuesWithOrderBy(
        transaction, databaseHelper_, DbSchema::kAssistantActionsTable,
        {
            { std::string(DbSchema::kAssistantActionsConversationId), StringFromInt(conversationId) },
            { std::string(DbSchema::kAssistantActionsStatus),
              std::string(DbSchema::kAssistantActionsStatusPending) },
        },
        DbSchema::kAssistantActionsId, /*asc=*/true);
}

bool AssistantActions::Decide(Transaction& transaction, int64_t id, std::string_view status) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
                kSqlDecide, StringFromInt(id), status, DbSchema::kAssistantActionsStatusPending).empty();
}

bool AssistantActions::SetResult(
    Transaction& transaction, int64_t id, std::string_view status, std::string_view resultJson) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
                kSqlSetResult, StringFromInt(id), status, resultJson,
                DbSchema::kAssistantActionsStatusConfirmed).empty();
}

}  // namespace TableHelpers
