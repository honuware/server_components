#pragma once

#include "db_schema/make_control_database_info.h"
#include "db_schema/site_jobs.h"
#include "db_schema/tenant_domains.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/database_access/transaction.h"

// The control database's `tenant_domains`, made in the test's own transaction, so
// it goes when the test ends. An app's test database is composed by the app, and
// need not have this table for the framework's tests to run in the app's suite.
// (`tenants` is composed by every app's test main.)
inline void CreateTenantDomainsTable(Transaction& transaction) {
    const bool previousMode = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(true);
    DbOps::CreateTable(transaction, DbSchema::MakeControlDatabaseInfo("control"),
        DbSchema::kTenantDomainsTable);
    DbOps::SetIfNotExistsMode(previousMode);
    transaction.RunSqlStatement(DbSchema::TenantDomainsOnePrimaryIndexSql());
}

// The same for `site_jobs` and `site_job_events`, and the `tenant_domains` they
// name.
inline void CreateSiteJobTables(Transaction& transaction) {
    CreateTenantDomainsTable(transaction);
    const bool previousMode = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(true);
    for (std::string_view table : {DbSchema::kSiteJobsTable, DbSchema::kSiteJobEventsTable}) {
        DbOps::CreateTable(transaction, DbSchema::MakeControlDatabaseInfo("control"), table);
    }
    DbOps::SetIfNotExistsMode(previousMode);
}
