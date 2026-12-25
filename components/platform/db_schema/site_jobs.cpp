#include "site_jobs.h"

#include "tenant_domains.h"
#include "tenants.h"

namespace DbSchema {

void MakeSiteJobsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kSiteJobsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kSiteJobsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnSimple(table, kSiteJobsKind, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kSiteJobsSiteKey, DB_TYPE_STRING);
    databaseInfo.AddColumnForeignKeyRefNullable(
        kTenantsTable, kTenantsId, table, kSiteJobsTenantId);
    databaseInfo.AddColumnForeignKeyRefNullable(
        kTenantDomainsTable, kTenantDomainsId, table, kSiteJobsDomainId);
    databaseInfo.AddColumnNotNullableWithDefault(table, kSiteJobsRequest, DB_TYPE_STRING, "'{}'");
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsProgress, DB_TYPE_STRING, "'{}'");
    databaseInfo.AddColumnSimple(table, kSiteJobsStep, DB_TYPE_STRING);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsStatus, DB_TYPE_STRING, "'queued'");
    databaseInfo.AddColumnNotNullableWithDefault(table, kSiteJobsDetail, DB_TYPE_STRING, "''");
    databaseInfo.AddColumnNotNullableWithDefault(table, kSiteJobsAttempts, DB_TYPE_BIGINT, "0");
    databaseInfo.AddColumnNullable(table, kSiteJobsNextRunUs, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsLeaseUntilUs, DB_TYPE_BIGINT, "0");
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsRequestedBy, DB_TYPE_STRING, "''");
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsConfirmedBy, DB_TYPE_STRING, "''");
    databaseInfo.AddColumnNullable(table, kSiteJobsConfirmedUs, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsCreatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobsUpdatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddCheckConstraint(table, kSiteJobsKindCheck,
        "kind IN ('create_site', 'add_domain', 'remove_domain', 'suspend_site', 'resume_site')");
    databaseInfo.AddCheckConstraint(table, kSiteJobsStatusCheck,
        "status IN ('queued', 'running', 'waiting', 'done', 'failed', 'cancelled')");
}

void MakeSiteJobEventsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kSiteJobEventsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kSiteJobEventsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnForeignKeyRef(kSiteJobsTable, kSiteJobsId, table, kSiteJobEventsJobId);
    databaseInfo.AddColumnSimple(table, kSiteJobEventsStep, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kSiteJobEventsOutcome, DB_TYPE_STRING);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobEventsMessage, DB_TYPE_STRING, "''");
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSiteJobEventsCreatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
}

}  // namespace DbSchema
