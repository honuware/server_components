#include "control_migrations.h"

#include "business_logic/migration/migration_namespace.h"
#include "db_schema/make_control_database_info.h"
#include "db_schema/site_jobs.h"
#include "db_schema/tenant_domains.h"
#include "sql_util/database_access/db_and_table_operations.h"

namespace Tenancy {
namespace {

// The table may be there already: a new control database is made with every
// table, then runs these.
void CreateControlTableIfMissing(Transaction& transaction, std::string_view table) {
    const bool previousMode = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(true);
    try {
        DbOps::CreateTable(transaction, DbSchema::MakeControlDatabaseInfo("control"), table);
    } catch (...) {
        DbOps::SetIfNotExistsMode(previousMode);
        throw;
    }
    DbOps::SetIfNotExistsMode(previousMode);
}

}  // namespace

std::vector<Migration::Migration> BuildControlMigrations() {
    return {
        {Migration::NamespacedMigrationId(kControlMigrationNamespace, "0001_tenant_domains"),
         [](Transaction& transaction) {
             CreateControlTableIfMissing(transaction, DbSchema::kTenantDomainsTable);
             transaction.RunSqlStatement(DbSchema::TenantDomainsOnePrimaryIndexSql());
         }},
        {Migration::NamespacedMigrationId(
             kControlMigrationNamespace, "0002_tenants_status_before_setup"),
         [](Transaction& transaction) {
             transaction.RunSqlStatement(
                 "ALTER TABLE tenants ADD COLUMN IF NOT EXISTS status_before_setup "
                 "VARCHAR NOT NULL DEFAULT ''");
         }},
        {Migration::NamespacedMigrationId(kControlMigrationNamespace, "0003_site_jobs"),
         [](Transaction& transaction) {
             CreateControlTableIfMissing(transaction, DbSchema::kSiteJobsTable);
             CreateControlTableIfMissing(transaction, DbSchema::kSiteJobEventsTable);
         }},
    };
}

}  // namespace Tenancy
