#include "assistant_messages.h"

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

AssistantMessages::AssistantMessages(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

int64_t AssistantMessages::AddMessage(Transaction& transaction, const NewAssistantMessage& message) {
    KeyValueTable row = {
        { std::string(DbSchema::kAssistantMessagesConversationId), StringFromInt(message.conversationId) },
        { std::string(DbSchema::kAssistantMessagesPosition), StringFromInt(message.position) },
        { std::string(DbSchema::kAssistantMessagesRole), message.role },
        { std::string(DbSchema::kAssistantMessagesContentJson), message.contentJson },
        { std::string(DbSchema::kAssistantMessagesDisplayText), message.displayText },
        { std::string(DbSchema::kAssistantMessagesInputTokens), StringFromInt(message.inputTokens) },
        { std::string(DbSchema::kAssistantMessagesOutputTokens), StringFromInt(message.outputTokens) },
        { std::string(DbSchema::kAssistantMessagesCacheReadTokens), StringFromInt(message.cacheReadTokens) },
        { std::string(DbSchema::kAssistantMessagesCacheWrite5mTokens), StringFromInt(message.cacheWrite5mTokens) },
        { std::string(DbSchema::kAssistantMessagesCacheWrite1hTokens), StringFromInt(message.cacheWrite1hTokens) },
        { std::string(DbSchema::kAssistantMessagesCostMicros), StringFromInt(message.costMicros) },
    };
    if (!message.stopReason.empty()) {
        row[std::string(DbSchema::kAssistantMessagesStopReason)] = message.stopReason;
    }
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kAssistantMessagesTable, row);
}

KeyValueTable AssistantMessages::LookupMessage(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kAssistantMessagesTable,
        DbSchema::kAssistantMessagesId, StringFromInt(id));
}

KeyValueTableArray AssistantMessages::GetMessages(Transaction& transaction, int64_t conversationId) const {
    return DbCrud::GetRowsByValuesWithOrderBy(
        transaction, databaseHelper_, DbSchema::kAssistantMessagesTable,
        { { std::string(DbSchema::kAssistantMessagesConversationId), StringFromInt(conversationId) } },
        DbSchema::kAssistantMessagesPosition, /*asc=*/true);
}

void AssistantMessages::SetFeedback(
    Transaction& transaction, int64_t id, std::string_view feedback, std::string_view note) {
    // The NULL keyword is allowed only on the path where nothing the person
    // typed is in the row: a note that says "NULL" stays their word.
    if (feedback.empty()) {
        DbCrud::UpdateRow(
            transaction, databaseHelper_, DbSchema::kAssistantMessagesTable,
            DbSchema::kAssistantMessagesId, StringFromInt(id),
            {
                { std::string(DbSchema::kAssistantMessagesFeedback), "NULL" },
                { std::string(DbSchema::kAssistantMessagesFeedbackNote), "NULL" },
            },
            { "NULL" });
        return;
    }
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantMessagesTable,
        DbSchema::kAssistantMessagesId, StringFromInt(id),
        {
            { std::string(DbSchema::kAssistantMessagesFeedback), std::string(feedback) },
            { std::string(DbSchema::kAssistantMessagesFeedbackNote), std::string(note) },
        });
}

void AssistantMessages::ReplaceContent(
    Transaction& transaction, int64_t id, const std::string& contentJson) {
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantMessagesTable,
        DbSchema::kAssistantMessagesId, StringFromInt(id),
        { { std::string(DbSchema::kAssistantMessagesContentJson), contentJson } });
}

void AssistantMessages::HideWords(Transaction& transaction, int64_t id) {
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantMessagesTable,
        DbSchema::kAssistantMessagesId, StringFromInt(id),
        { { std::string(DbSchema::kAssistantMessagesDisplayText), "" } });
}

}  // namespace TableHelpers
