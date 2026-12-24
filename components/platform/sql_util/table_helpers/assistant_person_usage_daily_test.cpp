#include "sql_util/table_helpers/assistant_person_usage_daily.h"

#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(AssistantPersonUsageDailyTableTest, CountsTheDayAndTheMonthUpToIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonUsageCounts", [&](Transaction& transaction) {
        const int64_t mine = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t other = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        AssistantPersonUsageDaily usage(testDb.GetDatabaseHelper());
        EXPECT_EQ(usage.GetCounts(transaction, mine, 130, 100).month, 0);

        usage.AddMessage(transaction, mine, 99, "member");   // the month before
        usage.AddMessage(transaction, mine, 100, "member");  // the 1st
        usage.AddMessage(transaction, mine, 130, "member");
        usage.AddMessage(transaction, mine, 130, "member");
        usage.AddMessage(transaction, mine, 130, "staff");  // promoted since; still theirs
        usage.AddMessage(transaction, other, 130, "member");

        const AssistantPersonUsageDaily::Counts counts = usage.GetCounts(transaction, mine, 130, 100);
        EXPECT_EQ(counts.day, 3);
        EXPECT_EQ(counts.month, 4);
    });
}

TEST(AssistantPersonUsageDailyTableTest, RemoveMessageTakesBackOneAndNeverGoesBelowNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonUsageRemove", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantPersonUsageDaily usage(testDb.GetDatabaseHelper());
        usage.RemoveMessage(transaction, person, 100, "member");  // nothing there
        usage.AddMessage(transaction, person, 100, "member");
        usage.AddMessage(transaction, person, 100, "staff");
        usage.RemoveMessage(transaction, person, 100, "member");
        EXPECT_EQ(usage.GetCounts(transaction, person, 100, 100).day, 1) << "the other tier's stays";
        usage.RemoveMessage(transaction, person, 100, "member");
        EXPECT_EQ(usage.GetCounts(transaction, person, 100, 100).day, 1);
    });
}

TEST(AssistantPersonUsageDailyTableTest, DeleteBeforeKeepsTheDayItNames) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonUsageDelete", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantPersonUsageDaily usage(testDb.GetDatabaseHelper());
        usage.AddMessage(transaction, person, 99, "member");
        usage.AddMessage(transaction, person, 100, "member");

        EXPECT_EQ(usage.DeleteBefore(transaction, 100), 1);
        EXPECT_EQ(usage.GetCounts(transaction, person, 100, 0).month, 1);
    });
}

}  // namespace
}  // namespace TableHelpers
