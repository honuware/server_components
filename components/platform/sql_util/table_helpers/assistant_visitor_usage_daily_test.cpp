#include "sql_util/table_helpers/assistant_visitor_usage_daily.h"

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

constexpr std::string_view kBrowser = DbSchema::kAssistantVisitorUsageDailyByBrowser;
constexpr std::string_view kAddress = DbSchema::kAssistantVisitorUsageDailyByAddress;

TEST(AssistantVisitorUsageDailyTableTest, CountsTheDayAndTheMonthUpToItForEachKey) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorUsageCounts", [&](Transaction& transaction) {
        AssistantVisitorUsageDaily usage(testDb.GetDatabaseHelper());
        EXPECT_EQ(usage.GetCounts(transaction, kBrowser, "k", 130, 100).month, 0);

        usage.AddMessage(transaction, kBrowser, "k", 99);   // the month before
        usage.AddMessage(transaction, kBrowser, "k", 100);  // the 1st
        usage.AddMessage(transaction, kBrowser, "k", 130);
        usage.AddMessage(transaction, kBrowser, "k", 130);
        usage.AddMessage(transaction, kBrowser, "other", 130);
        usage.AddMessage(transaction, kAddress, "k", 130);  // the same text, another kind

        const AssistantVisitorUsageDaily::Counts mine =
            usage.GetCounts(transaction, kBrowser, "k", 130, 100);
        EXPECT_EQ(mine.day, 2);
        EXPECT_EQ(mine.month, 3);
        EXPECT_EQ(usage.GetCounts(transaction, kAddress, "k", 130, 100).month, 1);
    });
}

TEST(AssistantVisitorUsageDailyTableTest, DeleteBeforeKeepsTheDayItNames) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorUsageDelete", [&](Transaction& transaction) {
        AssistantVisitorUsageDaily usage(testDb.GetDatabaseHelper());
        usage.AddMessage(transaction, kBrowser, "k", 99);
        usage.AddMessage(transaction, kBrowser, "k", 100);

        EXPECT_EQ(usage.DeleteBefore(transaction, 100), 1);
        EXPECT_EQ(usage.GetCounts(transaction, kBrowser, "k", 100, 0).month, 1);
    });
}

}  // namespace
}  // namespace TableHelpers
