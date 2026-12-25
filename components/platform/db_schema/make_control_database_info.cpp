#include "make_control_database_info.h"

#include "schema_migrations.h"
#include "site_jobs.h"
#include "tenant_domains.h"
#include "tenants.h"

namespace DbSchema {

DatabaseInfo MakeControlDatabaseInfo(std::string_view controlDatabaseName) {
    DatabaseInfo databaseInfo(controlDatabaseName);
    MakeTenantsTable(databaseInfo);
    MakeTenantDomainsTable(databaseInfo);
    MakeSiteJobsTable(databaseInfo);
    MakeSiteJobEventsTable(databaseInfo);
    MakeSchemaMigrationsTable(databaseInfo);
    return databaseInfo;
}

}  // namespace DbSchema
