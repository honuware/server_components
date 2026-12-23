#include "sql_util/table_helpers/assistant_actions.h"

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

struct Scene {
    int64_t person = 0;
    int64_t conversation = 0;
};

Scene MakeScene(Transaction& transaction, TestDatabaseUtil& testDb) {
    Scene scene;
    scene.person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
    scene.conversation = AssistantConversations(testDb.GetDatabaseHelper()).AddConversation(
        transaction, scene.person, DbSchema::kAssistantTierMember, "t", "s");
    return scene;
}

TEST(AssistantActionsTableTest, AnActionWaitsUntilItIsConfirmedAndThenHasAResult) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ActionsConfirm", [&](Transaction& transaction) {
        const Scene scene = MakeScene(transaction, testDb);
        AssistantActions actions(testDb.GetDatabaseHelper());
        const int64_t id = actions.AddPendingAction(
            transaction, scene.conversation, scene.person, "toolu_1", "book",
            R"({"id":1})", R"({"title":"Book"})");

        KeyValueTable row = actions.GetAction(transaction, id);
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsStatus), "pending");
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsPersonId), std::to_string(scene.person));
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsToolUseId), "toolu_1");
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsToolName), "book");
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsInputJson), R"({"id":1})");
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsCardJson), R"({"title":"Book"})");
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsDecidedUs), "");
        EXPECT_EQ(actions.GetPendingActions(transaction, scene.conversation).size(), 1u);

        // It can't have a result before the person said yes.
        EXPECT_FALSE(actions.SetResult(transaction, id, DbSchema::kAssistantActionsStatusDone, "{}"));

        EXPECT_TRUE(actions.Decide(transaction, id, DbSchema::kAssistantActionsStatusConfirmed));
        EXPECT_NE(Column(actions.GetAction(transaction, id), DbSchema::kAssistantActionsDecidedUs), "");
        EXPECT_TRUE(actions.GetPendingActions(transaction, scene.conversation).empty());

        EXPECT_TRUE(actions.SetResult(
            transaction, id, DbSchema::kAssistantActionsStatusDone, R"({"ok":true})"));
        row = actions.GetAction(transaction, id);
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsStatus), "done");
        EXPECT_EQ(Column(row, DbSchema::kAssistantActionsResultJson), R"({"ok":true})");
    });
}

TEST(AssistantActionsTableTest, OnlyTheFirstAnswerCounts) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ActionsOnce", [&](Transaction& transaction) {
        const Scene scene = MakeScene(transaction, testDb);
        AssistantActions actions(testDb.GetDatabaseHelper());
        const int64_t id = actions.AddPendingAction(
            transaction, scene.conversation, scene.person, "toolu_1", "book", "{}", "{}");

        EXPECT_TRUE(actions.Decide(transaction, id, DbSchema::kAssistantActionsStatusCancelled));
        EXPECT_FALSE(actions.Decide(transaction, id, DbSchema::kAssistantActionsStatusConfirmed));
        EXPECT_FALSE(actions.SetResult(transaction, id, DbSchema::kAssistantActionsStatusDone, "{}"));
        EXPECT_EQ(Column(actions.GetAction(transaction, id), DbSchema::kAssistantActionsStatus), "cancelled");

        // Last: the refusal ends the transaction's use.
        EXPECT_ANY_THROW(actions.AddPendingAction(
            transaction, scene.conversation, scene.person, "toolu_1", "book", "{}", "{}"))
            << "one tool call, one card";
    });
}

}  // namespace
}  // namespace TableHelpers
