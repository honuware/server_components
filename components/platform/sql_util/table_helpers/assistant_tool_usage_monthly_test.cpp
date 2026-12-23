#include "sql_util/table_helpers/assistant_tool_usage_monthly.h"

#include <map>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(AssistantToolUsageMonthlyTableTest, CallsAndRefusalsAreCountedPerToolAndMonth) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ToolUsage", [&](Transaction& transaction) {
        AssistantToolUsageMonthly usage(testDb.GetDatabaseHelper());
        usage.AddCall(transaction, 1000, "page_open", false);
        usage.AddCall(transaction, 1000, "page_open", true);
        usage.AddCall(transaction, 1000, "class_list", false);
        usage.AddCall(transaction, 2000, "page_open", false);

        using CallsAndRefusals = std::pair<std::string, std::string>;
        std::map<std::string, CallsAndRefusals> byTool;
        for (const KeyValueTable& row : usage.GetMonth(transaction, 1000)) {
            byTool[row.at(std::string(DbSchema::kAssistantToolUsageMonthlyToolName))] = {
                row.at(std::string(DbSchema::kAssistantToolUsageMonthlyCalls)),
                row.at(std::string(DbSchema::kAssistantToolUsageMonthlyRefusals)) };
        }
        EXPECT_EQ(byTool.size(), 2u);
        EXPECT_EQ(byTool["page_open"], CallsAndRefusals("2", "1"));
        EXPECT_EQ(byTool["class_list"], CallsAndRefusals("1", "0"));
    });
}

}  // namespace
}  // namespace TableHelpers
