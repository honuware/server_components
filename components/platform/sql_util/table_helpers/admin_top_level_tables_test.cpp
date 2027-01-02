#include "sql_util/table_helpers/admin_top_level_tables.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "sql_util/database_common.h"
#include "util/file_util.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/table_matcher.h"
#include "db_schema/admin_top_level_tables.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using ::testing::UnorderedElementsAre;

TEST(AdminTopLevelTablesTest, AddAdminTopLevelTablesAndGetAdminTopLevelTablesBasic)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("AddAndGetAdminTopLevelTablesBasic", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        AdminTopLevelTables adminTopLevelTables(databaseHelper);
        adminTopLevelTables.AddAdminTopLevelTable(transaction, "table1");
        adminTopLevelTables.AddAdminTopLevelTable(transaction, "table2");

        EXPECT_THAT(
            adminTopLevelTables.GetAdminTopLevelTables(transaction), 
            UnorderedElementsAre("table1", "table2"));
        });
}

// Without an ORDER BY, Postgres gives the rows as they're stored: nearly always
// as they were added, but now and then a row fills a gap an earlier test left.
// So there are ten names, last one first: gaps can't put all ten in order.
TEST(AdminTopLevelTablesTest, GetAdminTopLevelTablesComeInNameOrderHoweverTheyWereAdded)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("GetAdminTopLevelTablesInNameOrder", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        AdminTopLevelTables adminTopLevelTables(databaseHelper);
        for (const char* name : { "table10", "table09", "table08", "table07", "table06",
                                  "table05", "table04", "table03", "table02", "table01" }) {
            adminTopLevelTables.AddAdminTopLevelTable(transaction, name);
        }

        EXPECT_THAT(
            adminTopLevelTables.GetAdminTopLevelTables(transaction),
            ElementsAre("table01", "table02", "table03", "table04", "table05",
                        "table06", "table07", "table08", "table09", "table10"));
        });
}

TEST(AdminTopLevelTablesTest, DeleteAdminTopLevelTableBasic)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("DeleteAdminTopLevelTableBasic", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
        AdminTopLevelTables adminTopLevelTables(databaseHelper);
        adminTopLevelTables.AddAdminTopLevelTable(transaction, "table1");
        adminTopLevelTables.AddAdminTopLevelTable(transaction, "table2");
        EXPECT_THAT(
            adminTopLevelTables.GetAdminTopLevelTables(transaction),
            UnorderedElementsAre("table1", "table2"));
        adminTopLevelTables.DeleteAdminTopLevelTable(transaction, "table1");
        EXPECT_THAT(
            adminTopLevelTables.GetAdminTopLevelTables(transaction),
            UnorderedElementsAre("table2"));
        adminTopLevelTables.DeleteAdminTopLevelTable(transaction, "table2");
        EXPECT_THAT(
            adminTopLevelTables.GetAdminTopLevelTables(transaction),
            UnorderedElementsAre());
        });
}

TEST(AdminTopLevelTablesTest, IsAdminTopLevelTablesBasic)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("IsAdminTopLevelTablesBasic", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        AdminTopLevelTables adminTopLevelTables(databaseHelper);
        ASSERT_FALSE(adminTopLevelTables.IsTableAdminTopLevel(transaction, "table1"));
        adminTopLevelTables.AddAdminTopLevelTable(transaction, "table1");
        ASSERT_TRUE(adminTopLevelTables.IsTableAdminTopLevel(transaction, "table1"));
        });
}

} // namespace {
} // namespace TableHelpers {