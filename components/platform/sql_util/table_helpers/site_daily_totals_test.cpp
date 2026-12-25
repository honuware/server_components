#include "sql_util/table_helpers/site_daily_totals.h"

#include <gtest/gtest.h>

#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(SiteDailyTotalsTest, ReplacesASitesDayAndSetsOneOfThem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SiteDailyTotals", [&](Transaction& transaction) {
        CreateConsoleTables(transaction);
        const int64_t site = std::stoll(transaction.RunSqlStatementReturningOneValue(
            "INSERT INTO tenants (site_key, database_name, display_name) "
            "VALUES ('sdt', 'sdt', 'S') RETURNING id"));
        SiteDailyTotals totals;
        using Map = std::map<std::string, int64_t>;
        EXPECT_TRUE(totals.ForDay(transaction, site, "2026-12-24").empty());
        totals.Replace(transaction, site, "2026-12-24", {{"people", 3}, {"sales", 9'000'000'000}});
        totals.Replace(transaction, site, "2026-12-25", {{"people", 4}});
        totals.Replace(transaction, site, "2026-12-24", {{"people", 5}});
        EXPECT_EQ(totals.ForDay(transaction, site, "2026-12-24"), (Map{{"people", 5}}));
        totals.Set(transaction, site, "2026-12-24", "count_failed", 1);
        totals.Set(transaction, site, "2026-12-24", "count_failed", 2);
        EXPECT_EQ(totals.ForDay(transaction, site, "2026-12-24"),
            (Map{{"people", 5}, {"count_failed", 2}}));
        EXPECT_EQ(totals.ForDay(transaction, site, "2026-12-25"), (Map{{"people", 4}}));
        EXPECT_TRUE(totals.ForDay(transaction, site + 1, "2026-12-24").empty());
    });
}

}  // namespace
}  // namespace TableHelpers
