#include "sql_util/table_helpers/assistant_messages.h"

#include <vector>

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

int64_t AddConversation(Transaction& transaction, TestDatabaseUtil& testDb) {
    const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
    return AssistantConversations(testDb.GetDatabaseHelper()).AddConversation(
        transaction, person, DbSchema::kAssistantTierMember, "t", "s");
}

// Claude refuses a thinking block that comes back changed, so spacing, key
// order, escapes and accents all have to survive.
TEST(AssistantMessagesTableTest, TheContentComesBackByteForByteWithItsUsage) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MessagesAdd", [&](Transaction& transaction) {
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const std::string content =
            "[ {\"type\":\"thinking\",  \"signature\":\"a+/=\",\"thinking\":\"\\u00e9 caf\xC3\xA9\\n\"} ]";
        NewAssistantMessage message;
        message.conversationId = AddConversation(transaction, testDb);
        message.position = 1;
        message.role = DbSchema::kAssistantMessagesRoleAssistant;
        message.contentJson = content;
        message.displayText = "Hello";
        message.inputTokens = 1;
        message.outputTokens = 2;
        message.cacheReadTokens = 3;
        message.cacheWrite5mTokens = 4;
        message.cacheWrite1hTokens = 5;
        message.costMicros = 6;
        message.stopReason = "end_turn";

        const KeyValueTable row = messages.LookupMessage(transaction, messages.AddMessage(transaction, message));

        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesContentJson), content);
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesDisplayText), "Hello");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesRole), "assistant");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesInputTokens), "1");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesOutputTokens), "2");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesCacheReadTokens), "3");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesCacheWrite5mTokens), "4");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesCacheWrite1hTokens), "5");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesCostMicros), "6");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesStopReason), "end_turn");
        EXPECT_NE(Column(row, DbSchema::kAssistantMessagesCreatedUs), "");
    });
}

TEST(AssistantMessagesTableTest, MessagesComeBackByPositionWhateverOrderTheyWereAddedIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MessagesOrder", [&](Transaction& transaction) {
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const int64_t conversation = AddConversation(transaction, testDb);
        for (int position : { 10, 2, 1 }) {
            messages.AddMessage(transaction, {
                .conversationId = conversation, .position = position, .role = "user",
                .contentJson = "[]", .displayText = std::to_string(position) });
        }

        std::vector<std::string> shown;
        for (const KeyValueTable& row : messages.GetMessages(transaction, conversation)) {
            shown.push_back(Column(row, DbSchema::kAssistantMessagesDisplayText));
        }
        EXPECT_EQ(shown, (std::vector<std::string>{ "1", "2", "10" }));

        // Last: the refusal ends the transaction's use.
        EXPECT_ANY_THROW(messages.AddMessage(transaction, {
            .conversationId = conversation, .position = 2, .role = "user", .contentJson = "[]" }));
    });
}

TEST(AssistantMessagesTableTest, FeedbackIsSetWithItsNoteAndTakenBack) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MessagesFeedback", [&](Transaction& transaction) {
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const int64_t id = messages.AddMessage(transaction, {
            .conversationId = AddConversation(transaction, testDb), .position = 1,
            .role = "assistant", .contentJson = "[]" });
        EXPECT_EQ(Column(messages.LookupMessage(transaction, id), DbSchema::kAssistantMessagesFeedback), "");

        // A note is the person's words, never SQL.
        messages.SetFeedback(transaction, id, DbSchema::kAssistantMessagesFeedbackDown, "NULL");
        const KeyValueTable row = messages.LookupMessage(transaction, id);
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesFeedback), "down");
        EXPECT_EQ(Column(row, DbSchema::kAssistantMessagesFeedbackNote), "NULL");

        messages.SetFeedback(transaction, id, "", "");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM assistant_messages WHERE id = $1 "
                      "AND feedback IS NULL AND feedback_note IS NULL", std::to_string(id)), "1");
    });
}

TEST(AssistantMessagesTableTest, ContentIsReplacedForThatMessageAlone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MessagesReplace", [&](Transaction& transaction) {
        AssistantMessages messages(testDb.GetDatabaseHelper());
        NewAssistantMessage message;
        message.conversationId = AddConversation(transaction, testDb);
        message.role = DbSchema::kAssistantMessagesRoleSystem;
        message.contentJson = "[ 1]";
        const int64_t changed = messages.AddMessage(transaction, message);
        message.position = 1;
        const int64_t other = messages.AddMessage(transaction, message);
        messages.ReplaceContent(transaction, changed, "[ 1, 2 ]");
        EXPECT_EQ(Column(messages.LookupMessage(transaction, changed), DbSchema::kAssistantMessagesContentJson), "[ 1, 2 ]");
        EXPECT_EQ(Column(messages.LookupMessage(transaction, other), DbSchema::kAssistantMessagesContentJson), "[ 1]");
    });
}

TEST(AssistantMessagesTableTest, HiddenWordsAreGoneForThePersonAndKeptForTheModel) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MessagesHide", [&](Transaction& transaction) {
        AssistantMessages messages(testDb.GetDatabaseHelper());
        NewAssistantMessage message;
        message.conversationId = AddConversation(transaction, testDb);
        message.role = DbSchema::kAssistantMessagesRoleAssistant;
        message.contentJson = "[ 1]";
        message.displayText = "Hello";
        const int64_t hidden = messages.AddMessage(transaction, message);
        message.position = 1;
        const int64_t other = messages.AddMessage(transaction, message);
        messages.HideWords(transaction, hidden);
        EXPECT_EQ(Column(messages.LookupMessage(transaction, hidden), DbSchema::kAssistantMessagesDisplayText), "");
        EXPECT_EQ(Column(messages.LookupMessage(transaction, hidden), DbSchema::kAssistantMessagesContentJson), "[ 1]");
        EXPECT_EQ(Column(messages.LookupMessage(transaction, other), DbSchema::kAssistantMessagesDisplayText), "Hello");
    });
}

}  // namespace
}  // namespace TableHelpers
