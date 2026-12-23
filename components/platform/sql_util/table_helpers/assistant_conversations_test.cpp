#include "sql_util/table_helpers/assistant_conversations.h"

#include <cstdint>

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_actions.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

TEST(AssistantConversationsTableTest, ANewConversationIsOpenAndHasUsedNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsAdd", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantConversations conversations(testDb.GetDatabaseHelper());

        const int64_t id = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierStaff, "tools", "system");

        const KeyValueTable row = conversations.GetConversation(transaction, id);
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsPersonId), std::to_string(person));
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsStatus), "open");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsTier), "staff");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsToolsHash), "tools");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsSystemHash), "system");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsTurnStartedUs), "");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsLargestPromptTokens), "0");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsCostMicros), "0");

        conversations.SetStatus(transaction, id, DbSchema::kAssistantConversationsStatusCapped);
        EXPECT_EQ(Column(conversations.GetConversation(transaction, id),
                         DbSchema::kAssistantConversationsStatus), "capped");
    });
}

TEST(AssistantConversationsTableTest, ATurnIsFoundUntilItFinishesAndOnlyForItsPerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsTurn", [&](Transaction& transaction) {
        const int64_t mine = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t other = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t id = conversations.AddConversation(
            transaction, mine, DbSchema::kAssistantTierMember, "t", "s");
        EXPECT_FALSE(conversations.HasTurnStartedSince(transaction, mine, 0));

        conversations.StartTurn(transaction, id, 1000);
        EXPECT_TRUE(conversations.HasTurnStartedSince(transaction, mine, 999));
        EXPECT_FALSE(conversations.HasTurnStartedSince(transaction, mine, 1000));
        EXPECT_FALSE(conversations.HasTurnStartedSince(transaction, other, 0));
        EXPECT_EQ(Column(conversations.GetConversation(transaction, id),
                         DbSchema::kAssistantConversationsLastMessageUs), "1000");

        EXPECT_TRUE(conversations.FinishTurn(transaction, id, 1000));
        EXPECT_FALSE(conversations.HasTurnStartedSince(transaction, mine, 0));
    });
}

// A turn given up on finishes late, after a newer one was let in.
TEST(AssistantConversationsTableTest, ALateFinishLeavesTheNewerTurnRunning) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsLateFinish", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t id = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");
        conversations.StartTurn(transaction, id, 1000);
        conversations.StartTurn(transaction, id, 2000);

        EXPECT_FALSE(conversations.FinishTurn(transaction, id, 1000));
        EXPECT_TRUE(conversations.HasTurnStartedSince(transaction, person, 1500));
    });
}

TEST(AssistantConversationsTableTest, ModelCallsAddUpAndTheLargestPromptStays) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsModelCalls", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t id = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");

        conversations.AddModelCall(transaction, id, 9000, 500);
        conversations.AddModelCall(transaction, id, 8000, 70);

        const KeyValueTable row = conversations.GetConversation(transaction, id);
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsLargestPromptTokens), "9000");
        EXPECT_EQ(Column(row, DbSchema::kAssistantConversationsCostMicros), "570");
    });
}

TEST(AssistantConversationsTableTest, DeletingOldOnesTakesTheirMessagesAndActions) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsDelete", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantConversations conversations(db);
        AssistantMessages messages(db);
        AssistantActions actions(db);
        const int64_t old = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");
        const int64_t atTheEdge = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");
        conversations.StartTurn(transaction, old, 999);
        conversations.StartTurn(transaction, atTheEdge, 1000);
        messages.AddMessage(transaction, {
            .conversationId = old, .position = 1, .role = "user", .contentJson = "[]" });
        const int64_t action = actions.AddPendingAction(transaction, old, person, "tu", "tool", "{}", "{}");

        EXPECT_EQ(conversations.DeleteLastMessagedBefore(transaction, 1000), 1);

        EXPECT_TRUE(conversations.GetConversation(transaction, old).empty());
        EXPECT_FALSE(conversations.GetConversation(transaction, atTheEdge).empty());
        EXPECT_TRUE(messages.GetMessages(transaction, old).empty());
        EXPECT_TRUE(actions.GetAction(transaction, action).empty());
    });
}

TEST(AssistantConversationsTableTest, ADeletedPersonsConversationsGoWithThem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsPersonDeleted", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t id = AssistantConversations(db).AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");

        People(db).DeletePerson(transaction, person);

        EXPECT_TRUE(AssistantConversations(db).GetConversation(transaction, id).empty());
    });
}

// A visitor's id and a person's can be the same number, and stay apart.
TEST(AssistantConversationsTableTest, AVisitorsConversationsAreTheirsAndNobodyElses) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationsVisitor", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        transaction.RunSqlStatement(
            "INSERT INTO assistant_visitors (id, visitor_key, address_key, notice_version) "
            "VALUES ($1, 'v', 'a', 1)", StringFromInt(person));
        const int64_t visitor = AskerIdOfVisitor(person);
        AssistantConversations conversations(db);
        const int64_t members = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");
        const int64_t visitors = conversations.AddConversation(
            transaction, visitor, DbSchema::kAssistantTierVisitor, "t", "s");

        EXPECT_EQ(Column(conversations.GetConversation(transaction, members),
                         DbSchema::kAssistantConversationsPersonId), StringFromInt(person));
        EXPECT_EQ(Column(conversations.GetConversation(transaction, visitors),
                         DbSchema::kAssistantConversationsPersonId), StringFromInt(visitor));

        conversations.StartTurn(transaction, visitors, 1000);
        EXPECT_TRUE(conversations.HasTurnStartedSince(transaction, visitor, 999));
        EXPECT_FALSE(conversations.HasTurnStartedSince(transaction, person, 999));
        EXPECT_EQ(conversations.CountStartedSince(transaction, visitor, 0), 1);
        EXPECT_EQ(conversations.CountStartedSince(transaction, visitor, INT64_MAX), 0);

        EXPECT_EQ(conversations.EndOpenConversations(transaction, visitor), 1);
        EXPECT_EQ(conversations.EndOpenConversations(transaction, visitor), 0);
        EXPECT_EQ(Column(conversations.GetConversation(transaction, visitors),
                         DbSchema::kAssistantConversationsStatus), "ended");
        EXPECT_EQ(Column(conversations.GetConversation(transaction, members),
                         DbSchema::kAssistantConversationsStatus), "open");

        conversations.StartTurn(transaction, members, 1000);
        EXPECT_EQ(conversations.DeleteVisitorsLastMessagedBefore(transaction, 1000), 0);
        EXPECT_EQ(conversations.DeleteVisitorsLastMessagedBefore(transaction, 1001), 1);
        EXPECT_TRUE(conversations.GetConversation(transaction, visitors).empty());
        EXPECT_FALSE(conversations.GetConversation(transaction, members).empty());
    });
}

}  // namespace
}  // namespace TableHelpers
