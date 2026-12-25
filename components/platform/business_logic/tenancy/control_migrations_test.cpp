#include "control_migrations.h"

#include <set>
#include <string>

#include <gtest/gtest.h>

#include "db_schema/tenant_domains.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/table_helpers/schema_migrations.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"

namespace Tenancy {
namespace {

TEST(ControlDatabaseMigrationsTest, IdsAreTheControlDatabasesOwnAndDistinct) {
    std::set<std::string> ids;
    for (const Migration::Migration& migration : BuildControlMigrations()) {
        EXPECT_EQ(migration.id.rfind("control/", 0), 0u) << migration.id;
        EXPECT_TRUE(ids.insert(migration.id).second) << migration.id;
    }
    EXPECT_TRUE(ids.count("control/0001_tenant_domains"));
    EXPECT_TRUE(ids.count("control/0002_tenants_status_before_setup"));
    EXPECT_TRUE(ids.count("control/0003_site_jobs"));
    EXPECT_TRUE(ids.count("control/0004_operator_codes"));
    EXPECT_TRUE(ids.count("control/0005_support_access"));
    EXPECT_TRUE(ids.count("control/0006_site_daily_totals"));
}

TEST(ControlDatabaseMigrationsTest, AddsTheDomainsTableOnceAndRunsAgain) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ControlMigrations", [&](Transaction& transaction) {
        const TransactionProviderPtr provider = MakeTestTransactionProvider(transaction);
        Migration::MigrationRunner runner(testDb.GetDatabaseHelper());
        const auto migrations = BuildControlMigrations();
        const bool mode = DbOps::IsIfNotExistsMode();
        EXPECT_EQ(runner.ApplyPending(*provider, migrations).applied.size(), migrations.size());
        EXPECT_EQ(DbOps::IsIfNotExistsMode(), mode) << "left as it was for other tables";
        EXPECT_EQ(runner.ApplyPending(*provider, migrations).skipped.size(), migrations.size());
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM pg_indexes WHERE indexname = $1",
            DbSchema::kTenantDomainsOnePrimaryIndex), "1");
        for (const char* table : {"site_jobs", "site_job_events"}) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                "SELECT to_regclass($1) IS NOT NULL", table), "t") << table;
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM pg_trigger WHERE tgname = 'support_events_append_only'"), "1");
    });
}

}  // namespace
}  // namespace Tenancy
