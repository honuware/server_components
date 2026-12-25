#include "make_control_database_info.h"

#include <set>
#include <string>

#include <gtest/gtest.h>

#include "make_framework_tables.h"
#include "schema_migrations.h"
#include "site_jobs.h"
#include "operator_codes.h"
#include "site_daily_totals.h"
#include "support_access.h"
#include "tenants.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/schema/database_info.h"
#include "tenant_domains.h"

namespace DbSchema {
namespace {

bool Contains(const StringArray& tables, std::string_view name) {
    for (const std::string& table : tables) {
        if (table == name) return true;
    }
    return false;
}

TEST(MakeControlDatabaseInfoTest, ContainsExactlyTheControlTables) {
    DatabaseInfo info = MakeControlDatabaseInfo("test_honuware_control");
    StringArray tables = info.GetAllTables();

    std::set<std::string> unique(tables.begin(), tables.end());
    EXPECT_EQ(unique.size(), 10u);
    for (std::string_view table : { kOperatorCodesTable, kOperatorSessionsTable,
             kSupportSignInsTable, kSupportEventsTable, kSiteDailyTotalsTable }) {
        EXPECT_TRUE(Contains(tables, table)) << table;
    }
    EXPECT_TRUE(Contains(tables, kTenantsTable));
    EXPECT_TRUE(Contains(tables, kTenantDomainsTable));
    EXPECT_TRUE(Contains(tables, kSiteJobsTable));
    EXPECT_TRUE(Contains(tables, kSiteJobEventsTable));
    EXPECT_TRUE(Contains(tables, kSchemaMigrationsTable));
    EXPECT_EQ(info.GetDatabaseName(), "test_honuware_control");
}

TEST(MakeControlDatabaseInfoTest, FrameworkTablesDoNotIncludeTenants) {
    // The control-only `tenants` table must never leak into the framework schema
    // that every tenant database is built from.
    DatabaseInfo info("test_framework");
    MakeFrameworkTables(info);

    EXPECT_FALSE(Contains(info.GetAllTables(), kTenantsTable));
    EXPECT_FALSE(Contains(info.GetAllTables(), kTenantDomainsTable));
    EXPECT_FALSE(Contains(info.GetAllTables(), kSiteJobsTable));
    EXPECT_FALSE(Contains(info.GetAllTables(), kSiteJobEventsTable));
    for (std::string_view table : { kOperatorCodesTable, kOperatorSessionsTable,
             kSupportSignInsTable, kSupportEventsTable, kSiteDailyTotalsTable }) {
        EXPECT_FALSE(Contains(info.GetAllTables(), table)) << table;
    }
    // schema_migrations, by contrast, IS a framework table (present in both).
    EXPECT_TRUE(Contains(info.GetAllTables(), kSchemaMigrationsTable));
}

TEST(MakeControlDatabaseInfoTest, TenantsTableColumnsUniquesAndDefaults) {
    DatabaseInfo info("test_honuware_control");
    MakeTenantsTable(info);
    const TableInfo& table = info.GetTableInfo(kTenantsTable);

    EXPECT_TRUE(table.GetColumn(kTenantsId).IsPrimaryKey());
    EXPECT_TRUE(table.GetColumn(kTenantsSiteKey).IsUnique());
    EXPECT_TRUE(table.GetColumn(kTenantsDatabaseName).IsUnique());
    EXPECT_FALSE(table.GetColumn(kTenantsDisplayName).IsUnique());

    std::string defaultValue;
    ASSERT_TRUE(table.GetColumn(kTenantsStatus).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "'active'");
    ASSERT_TRUE(table.GetColumn(kTenantsStatusBeforeSetup).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "''");
    ASSERT_TRUE(table.GetColumn(kTenantsMaxConnections).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "1");
    ASSERT_TRUE(table.GetColumn(kTenantsCreatedUs).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "now_us()");
    ASSERT_TRUE(table.GetColumn(kTenantsUpdatedUs).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "now_us()");
}

TEST(MakeControlDatabaseInfoTest, TenantDomainsColumnsDefaultsAndChecks) {
    const DatabaseInfo info = MakeControlDatabaseInfo("test_honuware_control");
    const TableInfo& table = info.GetTableInfo(kTenantDomainsTable);
    EXPECT_TRUE(table.GetColumn(kTenantDomainsId).IsPrimaryKey());
    EXPECT_TRUE(table.GetColumn(kTenantDomainsDomain).IsUnique());

    std::string defaultValue;
    ASSERT_TRUE(table.GetColumn(kTenantDomainsIsPrimary).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "FALSE");
    ASSERT_TRUE(table.GetColumn(kTenantDomainsDnsMode).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "'external'");
    ASSERT_TRUE(table.GetColumn(kTenantDomainsStatus).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "'pending_dns'");
    ASSERT_TRUE(table.GetColumn(kTenantDomainsStatusDetail).IsDefault(defaultValue));
    EXPECT_EQ(defaultValue, "''");

    const std::string sql = DbOps::GenerateCreateTableSql(info, kTenantDomainsTable);
    EXPECT_NE(sql.find("CHECK (dns_mode IN ('platform', 'external', 'route53'))"),
        std::string::npos) << sql;
    EXPECT_NE(sql.find(
        "CHECK (status IN ('pending_dns', 'pending_certificate', 'active', 'failed'))"),
        std::string::npos) << sql;
    EXPECT_EQ(TenantDomainsOnePrimaryIndexSql(),
        "CREATE UNIQUE INDEX IF NOT EXISTS tenant_domains_one_primary_idx "
        "ON tenant_domains (tenant_id) WHERE is_primary");
}

TEST(MakeControlDatabaseInfoTest, TheConsolesTablesHaveTheirRules) {
    const DatabaseInfo info = MakeControlDatabaseInfo("test_honuware_control");
    EXPECT_TRUE(info.GetTableInfo(kOperatorCodesTable)
                    .GetColumn(kOperatorCodesPersonId).IsUnique());
    EXPECT_TRUE(info.GetTableInfo(kOperatorSessionsTable)
                    .GetColumn(kOperatorSessionsSessionHash).IsUnique());
    EXPECT_TRUE(info.GetTableInfo(kSupportSignInsTable)
                    .GetColumn(kSupportSignInsTokenHash).IsUnique());
    const std::string events = DbOps::GenerateCreateTableSql(info, kSupportEventsTable);
    EXPECT_NE(events.find("kind IN ('started', 'ended')"), std::string::npos) << events;
    const std::string totals = DbOps::GenerateCreateTableSql(info, kSiteDailyTotalsTable);
    EXPECT_NE(totals.find("UNIQUE (tenant_id, day, metric)"), std::string::npos) << totals;
    EXPECT_EQ(SupportEventsAppendOnlySql().size(), 5u);
}

}  // namespace
}  // namespace DbSchema
