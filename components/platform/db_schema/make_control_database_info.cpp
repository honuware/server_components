#include "make_control_database_info.h"

#include "operator_codes.h"
#include "schema_migrations.h"
#include "site_jobs.h"
#include "site_daily_totals.h"
#include "support_access.h"
#include "tenant_domains.h"
#include "tenants.h"

namespace DbSchema {

DatabaseInfo MakeControlDatabaseInfo(std::string_view controlDatabaseName) {
    DatabaseInfo databaseInfo(controlDatabaseName);
    MakeTenantsTable(databaseInfo);
    MakeTenantDomainsTable(databaseInfo);
    MakeSiteJobsTable(databaseInfo);
    MakeSiteJobEventsTable(databaseInfo);
    MakeOperatorCodesTable(databaseInfo);
    MakeOperatorSessionsTable(databaseInfo);
    MakeSupportSignInsTable(databaseInfo);
    MakeSupportEventsTable(databaseInfo);
    MakeSiteDailyTotalsTable(databaseInfo);
    MakeSchemaMigrationsTable(databaseInfo);
    return databaseInfo;
}

}  // namespace DbSchema
