#include "sql_util/table_helpers/assistant_visitors.h"

#include <string>

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

std::string Column(const KeyValueTable& row, std::string_view name) {
    const auto found = row.find(std::string(name));
    return found == row.end() ? "(none)" : found->second;
}

TEST(AssistantVisitorsTableTest, AVisitorIsKnownByTheirKeyAndGotItAgainIsTheSameOne) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorsAcknowledge", [&](Transaction& transaction) {
        AssistantVisitors visitors(testDb.GetDatabaseHelper());
        EXPECT_TRUE(visitors.GetVisitorByKey(transaction, "k").empty());

        const int64_t id = visitors.Acknowledge(transaction, "k", "home", 1);
        EXPECT_NE(visitors.Acknowledge(transaction, "other", "home", 1), id);
        transaction.RunSqlStatement("UPDATE assistant_visitors SET acknowledged_us = 5, created_us = 5");
        EXPECT_EQ(visitors.Acknowledge(transaction, "k", "work", 2), id);

        const KeyValueTable row = visitors.GetVisitorByKey(transaction, "k");
        EXPECT_EQ(row, visitors.GetVisitor(transaction, id));
        EXPECT_EQ(Column(row, DbSchema::kAssistantVisitorsNoticeVersion), "2");
        EXPECT_EQ(Column(row, DbSchema::kAssistantVisitorsAddressKey), "work");
        EXPECT_EQ(Column(row, DbSchema::kAssistantVisitorsCreatedUs), "5");
        EXPECT_NE(Column(row, DbSchema::kAssistantVisitorsAcknowledgedUs), "5");
    });
}

TEST(AssistantVisitorsTableTest, NewOnesAreCountedByAddressAndTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorsCountNew", [&](Transaction& transaction) {
        AssistantVisitors visitors(testDb.GetDatabaseHelper());
        const int64_t mover = visitors.Acknowledge(transaction, "a", "home", 1);
        visitors.Acknowledge(transaction, "b", "home", 1);
        transaction.RunSqlStatement("UPDATE assistant_visitors SET created_us = 100");
        visitors.Acknowledge(transaction, "c", "home", 1);

        EXPECT_EQ(visitors.CountNewSince(transaction, "home", 99), 3);
        EXPECT_EQ(visitors.CountNewSince(transaction, "home", 100), 1);
        visitors.SetAddress(transaction, mover, "work");
        EXPECT_EQ(visitors.CountNewSince(transaction, "home", 99), 2);
        EXPECT_EQ(visitors.CountNewSince(transaction, "work", 99), 1);
    });
}

TEST(AssistantVisitorsTableTest, DeletingOldOnesTakesTheirConversations) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorsDelete", [&](Transaction& transaction) {
        AssistantVisitors visitors(testDb.GetDatabaseHelper());
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t old = visitors.Acknowledge(transaction, "old", "a", 1);
        const int64_t theirs = conversations.AddConversation(
            transaction, AskerIdOfVisitor(old), DbSchema::kAssistantTierVisitor, "t", "s");
        transaction.RunSqlStatement("UPDATE assistant_visitors SET acknowledged_us = 100");
        const int64_t recent = visitors.Acknowledge(transaction, "recent", "a", 1);

        EXPECT_EQ(visitors.DeleteAcknowledgedBefore(transaction, 100), 0);
        EXPECT_EQ(visitors.DeleteAcknowledgedBefore(transaction, 101), 1);
        EXPECT_TRUE(conversations.GetConversation(transaction, theirs).empty());
        EXPECT_FALSE(visitors.GetVisitor(transaction, recent).empty());
    });
}

TEST(AssistantVisitorsTableTest, AnAskerIdSaysWhetherItIsAVisitor) {
    EXPECT_TRUE(IsVisitorAsker(AskerIdOfVisitor(7)));
    EXPECT_FALSE(IsVisitorAsker(7));
    EXPECT_EQ(VisitorIdOfAsker(AskerIdOfVisitor(7)), 7);
}

}  // namespace
}  // namespace TableHelpers
