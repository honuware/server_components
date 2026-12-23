#include "sql_util/table_helpers/assistant_usage_monthly.h"

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

constexpr int64_t kMonth = 1000;
constexpr int64_t kOtherMonth = 2000;

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

TEST(AssistantUsageMonthlyTableTest, EachMonthAndTierAddsUpOnItsOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UsageAdd", [&](Transaction& transaction) {
        AssistantUsageMonthly usage(testDb.GetDatabaseHelper());
        EXPECT_TRUE(usage.GetMonth(transaction, kMonth, "member").empty());
        EXPECT_EQ(usage.GetMessages(transaction, kMonth, "member"), 0);

        const AssistantUsage one{ 1, 2, 3, 4, 5, 6, 7, 8, 9 };
        usage.Add(transaction, kMonth, "member", one);
        usage.Add(transaction, kMonth, "member", one);
        usage.Add(transaction, kMonth, "admin", one);
        usage.Add(transaction, kOtherMonth, "member", one);

        const KeyValueTable row = usage.GetMonth(transaction, kMonth, "member");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyConversations), "2");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyMessages), "4");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyInputTokens), "6");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyOutputTokens), "8");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyCacheReadTokens), "10");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyCacheWrite5mTokens), "12");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyCacheWrite1hTokens), "14");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyCostMicros), "16");
        EXPECT_EQ(Column(row, DbSchema::kAssistantUsageMonthlyRefusals), "18");
        EXPECT_EQ(usage.GetMessages(transaction, kMonth, "member"), 4);
        EXPECT_EQ(usage.GetMessages(transaction, kMonth, "admin"), 2);
    });
}

TEST(AssistantUsageMonthlyTableTest, TheStudioMonthIsEveryTiersCostAndAlerts) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UsageStudioMonth", [&](Transaction& transaction) {
        AssistantUsageMonthly usage(testDb.GetDatabaseHelper());
        EXPECT_EQ(usage.GetStudioMonth(transaction, kMonth).costMicros, 0);
        AssistantUsage cost;
        cost.costMicros = 10;
        cost.messages = 3;
        usage.Add(transaction, kMonth, "member", cost);
        usage.Add(transaction, kMonth, "staff", cost);
        usage.Add(transaction, kOtherMonth, "staff", cost);

        usage.SetAlertSent(transaction, kMonth, "staff",
                           DbSchema::kAssistantUsageMonthlyBudgetAlert80Cents, 2500);
        usage.SetAlertSent(transaction, kMonth, "member",
                           DbSchema::kAssistantUsageMonthlyGroupAlert100Messages, 300);

        const AssistantUsageMonthly::StudioMonth month = usage.GetStudioMonth(transaction, kMonth);
        EXPECT_EQ(month.costMicros, 20);
        EXPECT_EQ(month.messages, 6);
        EXPECT_EQ(month.budgetAlert80Cents, 2500);
        EXPECT_EQ(month.budgetAlert100Cents, 0);
        EXPECT_EQ(Column(usage.GetMonth(transaction, kMonth, "member"),
                         DbSchema::kAssistantUsageMonthlyGroupAlert100Messages), "300");
        EXPECT_EQ(usage.GetStudioMonth(transaction, kOtherMonth).budgetAlert80Cents, 0);
    });
}

}  // namespace
}  // namespace TableHelpers
