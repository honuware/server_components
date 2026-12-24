#include "tenant_domains.h"

#include <initializer_list>

#include "tenants.h"

namespace DbSchema {
namespace {

// "column IN ('a', 'b')", for a check constraint.
std::string OneOf(std::string_view column, std::initializer_list<std::string_view> values) {
    std::string expression = std::string(column) + " IN (";
    bool first = true;
    for (std::string_view value : values) {
        expression += std::string(first ? "'" : ", '") + std::string(value) + "'";
        first = false;
    }
    return expression + ")";
}

std::string Quoted(std::string_view value) {
    return "'" + std::string(value) + "'";
}

}  // namespace

void MakeTenantDomainsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kTenantDomainsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kTenantDomainsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnForeignKeyRef(kTenantsTable, kTenantsId, table, kTenantDomainsTenantId);
    databaseInfo.AddColumnUnique(table, kTenantDomainsDomain, DB_TYPE_STRING);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kTenantDomainsIsPrimary, DB_TYPE_BOOL, kDatabaseInfoDefaultFalse);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kTenantDomainsDnsMode, DB_TYPE_STRING, Quoted(kDnsModeExternal));
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kTenantDomainsStatus, DB_TYPE_STRING, Quoted(kDomainStatusPendingDns));
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kTenantDomainsStatusDetail, DB_TYPE_STRING, "''");
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kTenantDomainsCreatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kTenantDomainsUpdatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddCheckConstraint(table, kTenantDomainsDnsModeCheck,
        OneOf(kTenantDomainsDnsMode, {kDnsModePlatform, kDnsModeExternal, kDnsModeRoute53}));
    databaseInfo.AddCheckConstraint(table, kTenantDomainsStatusCheck,
        OneOf(kTenantDomainsStatus, {kDomainStatusPendingDns, kDomainStatusPendingCertificate,
            kDomainStatusActive, kDomainStatusFailed}));
}

std::string TenantDomainsOnePrimaryIndexSql() {
    return "CREATE UNIQUE INDEX IF NOT EXISTS " + std::string(kTenantDomainsOnePrimaryIndex) +
        " ON " + std::string(kTenantDomainsTable) + " (" + std::string(kTenantDomainsTenantId) +
        ") WHERE " + std::string(kTenantDomainsIsPrimary);
}

}  // namespace DbSchema
