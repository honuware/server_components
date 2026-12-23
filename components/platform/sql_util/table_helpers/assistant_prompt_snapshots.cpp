#include "assistant_prompt_snapshots.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

// One statement: after a deploy, two people often start the first conversation
// with a new prompt at the same moment, and neither may fail.
constexpr std::string_view kSqlSaveSnapshot =
    "INSERT INTO assistant_prompt_snapshots (tools_hash, system_hash, tools_json, system_json) "
    "VALUES ($1, $2, $3, $4) "
    "ON CONFLICT (tools_hash, system_hash) DO UPDATE SET last_used_us = now_us()";

constexpr std::string_view kSqlDeleteUnused =
    "WITH gone AS (DELETE FROM assistant_prompt_snapshots s WHERE s.last_used_us < $1 "
    "AND NOT EXISTS (SELECT 1 FROM assistant_conversations c "
    "WHERE c.tools_hash = s.tools_hash AND c.system_hash = s.system_hash) "
    "RETURNING 1) SELECT count(*) FROM gone";

}  // namespace

AssistantPromptSnapshots::AssistantPromptSnapshots(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

void AssistantPromptSnapshots::SaveSnapshot(
    Transaction& transaction,
    std::string_view toolsHash,
    std::string_view systemHash,
    std::string_view toolsJson,
    std::string_view systemJson) {
    transaction.RunSqlStatement(kSqlSaveSnapshot, toolsHash, systemHash, toolsJson, systemJson);
}

KeyValueTable AssistantPromptSnapshots::GetSnapshot(
    Transaction& transaction, std::string_view toolsHash, std::string_view systemHash) const {
    return DbCrud::LookupRowByValues(
        transaction, databaseHelper_, DbSchema::kAssistantPromptSnapshotsTable,
        {
            { std::string(DbSchema::kAssistantPromptSnapshotsToolsHash), std::string(toolsHash) },
            { std::string(DbSchema::kAssistantPromptSnapshotsSystemHash), std::string(systemHash) },
        });
}

int64_t AssistantPromptSnapshots::DeleteUnused(Transaction& transaction, int64_t lastUsedBeforeUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlDeleteUnused, StringFromInt(lastUsedBeforeUs)));
}

}  // namespace TableHelpers
