#include "assistant_conversations.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlFinishTurn =
    "UPDATE assistant_conversations SET turn_started_us = NULL "
    "WHERE id = $1 AND turn_started_us = $2 RETURNING id";

constexpr std::string_view kSqlHasTurnStartedSince =
    "SELECT EXISTS (SELECT 1 FROM assistant_conversations "
    "WHERE person_id = $1 AND turn_started_us > $2)";

// Added to in the database, so two calls finishing together both count.
constexpr std::string_view kSqlAddModelCall =
    "UPDATE assistant_conversations SET "
    "largest_prompt_tokens = GREATEST(largest_prompt_tokens, $2::bigint), "
    "cost_micros = cost_micros + $3::bigint WHERE id = $1";

constexpr std::string_view kSqlDeleteLastMessagedBefore =
    "WITH gone AS (DELETE FROM assistant_conversations "
    "WHERE last_message_us < $1 RETURNING 1) SELECT count(*) FROM gone";

}  // namespace

AssistantConversations::AssistantConversations(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

int64_t AssistantConversations::AddConversation(
    Transaction& transaction,
    int64_t personId,
    std::string_view tier,
    std::string_view toolsHash,
    std::string_view systemHash) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kAssistantConversationsTable,
        {
            { std::string(DbSchema::kAssistantConversationsPersonId), StringFromInt(personId) },
            { std::string(DbSchema::kAssistantConversationsStatus),
              std::string(DbSchema::kAssistantConversationsStatusOpen) },
            { std::string(DbSchema::kAssistantConversationsTier), std::string(tier) },
            { std::string(DbSchema::kAssistantConversationsToolsHash), std::string(toolsHash) },
            { std::string(DbSchema::kAssistantConversationsSystemHash), std::string(systemHash) },
        });
}

KeyValueTable AssistantConversations::GetConversation(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kAssistantConversationsTable,
        DbSchema::kAssistantConversationsId, StringFromInt(id));
}

void AssistantConversations::SetStatus(
    Transaction& transaction, int64_t id, std::string_view status) {
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantConversationsTable,
        DbSchema::kAssistantConversationsId, StringFromInt(id),
        { { std::string(DbSchema::kAssistantConversationsStatus), std::string(status) } });
}

void AssistantConversations::StartTurn(Transaction& transaction, int64_t id, int64_t startedUs) {
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantConversationsTable,
        DbSchema::kAssistantConversationsId, StringFromInt(id),
        {
            { std::string(DbSchema::kAssistantConversationsTurnStartedUs), StringFromInt(startedUs) },
            { std::string(DbSchema::kAssistantConversationsLastMessageUs), StringFromInt(startedUs) },
        });
}

bool AssistantConversations::FinishTurn(Transaction& transaction, int64_t id, int64_t startedUs) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
                kSqlFinishTurn, StringFromInt(id), StringFromInt(startedUs)).empty();
}

bool AssistantConversations::HasTurnStartedSince(
    Transaction& transaction, int64_t personId, int64_t sinceUs) const {
    return transaction.RunSqlStatementReturningOneValue(
               kSqlHasTurnStartedSince, StringFromInt(personId), StringFromInt(sinceUs)) == "t";
}

void AssistantConversations::AddModelCall(
    Transaction& transaction, int64_t id, int64_t promptTokens, int64_t costMicros) {
    transaction.RunSqlStatement(
        kSqlAddModelCall, StringFromInt(id), StringFromInt(promptTokens), StringFromInt(costMicros));
}

int64_t AssistantConversations::DeleteLastMessagedBefore(Transaction& transaction, int64_t beforeUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlDeleteLastMessagedBefore, StringFromInt(beforeUs)));
}

}  // namespace TableHelpers
