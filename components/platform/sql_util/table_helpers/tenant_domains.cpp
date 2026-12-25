#include "tenant_domains.h"

#include <stdexcept>
#include <utility>

#include "db_schema/tenant_domains.h"
#include "db_schema/tenants.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/domain_name.h"
#include "util/types.h"

namespace TableHelpers {
namespace {

std::string Name(std::string_view column) { return std::string(column); }

TenantDomainRow RowFromKeyValueTable(const KeyValueTable& row) {
    TenantDomainRow result;
    result.id = std::stoll(row.at(Name(DbSchema::kTenantDomainsId)));
    result.tenantId = std::stoll(row.at(Name(DbSchema::kTenantDomainsTenantId)));
    result.domain = row.at(Name(DbSchema::kTenantDomainsDomain));
    const std::string& isPrimary = row.at(Name(DbSchema::kTenantDomainsIsPrimary));
    result.isPrimary = isPrimary == "t" || isPrimary == "true";
    result.dnsMode = row.at(Name(DbSchema::kTenantDomainsDnsMode));
    result.status = row.at(Name(DbSchema::kTenantDomainsStatus));
    result.statusDetail = row.at(Name(DbSchema::kTenantDomainsStatusDetail));
    return result;
}

}  // namespace

TenantDomains::TenantDomains(DatabaseHelper databaseHelper)
    : databaseHelper_(std::move(databaseHelper)) {}

int64_t TenantDomains::Insert(Transaction& transaction, const TenantDomainRow& row) {
    if (!Util::IsDomainName(row.domain)) {
        throw std::invalid_argument("'" + row.domain +
            "' isn't a domain: give it in lower case, with no scheme, port, path or trailing dot");
    }
    if (row.isPrimary && row.status != DbSchema::kDomainStatusActive) {
        throw std::invalid_argument(
            "Domain '" + row.domain + "' can't be the primary before it's active");
    }
    KeyValueTable values = {
        {Name(DbSchema::kTenantDomainsTenantId), StringFromInt(row.tenantId)},
        {Name(DbSchema::kTenantDomainsDomain), row.domain},
        {Name(DbSchema::kTenantDomainsIsPrimary), row.isPrimary ? "true" : "false"},
        {Name(DbSchema::kTenantDomainsStatusDetail), row.statusDetail},
    };
    if (!row.dnsMode.empty()) {
        values[Name(DbSchema::kTenantDomainsDnsMode)] = row.dnsMode;
    }
    if (!row.status.empty()) {
        values[Name(DbSchema::kTenantDomainsStatus)] = row.status;
    }
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kTenantDomainsTable, values);
}

std::optional<TenantDomainRow> TenantDomains::LookupByDomain(
    Transaction& transaction, std::string_view domain) const {
    const KeyValueTable row = DbCrud::LookupRowByValue(transaction, databaseHelper_,
        DbSchema::kTenantDomainsTable, DbSchema::kTenantDomainsDomain, domain);
    return row.empty() ? std::nullopt : std::optional(RowFromKeyValueTable(row));
}

std::optional<TenantDomainRow> TenantDomains::LookupById(
    Transaction& transaction, int64_t id) const {
    const KeyValueTable row = DbCrud::LookupRowByValue(transaction, databaseHelper_,
        DbSchema::kTenantDomainsTable, DbSchema::kTenantDomainsId, StringFromInt(id));
    return row.empty() ? std::nullopt : std::optional(RowFromKeyValueTable(row));
}

std::vector<TenantDomainRow> TenantDomains::ListByTenant(
    Transaction& transaction, int64_t tenantId) const {
    const KeyValueTable filter = {
        {Name(DbSchema::kTenantDomainsTenantId), StringFromInt(tenantId)}};
    std::vector<TenantDomainRow> result;
    for (const KeyValueTable& row : DbCrud::GetRowsByValuesWithOrderBy(transaction,
             databaseHelper_, DbSchema::kTenantDomainsTable, filter,
             DbSchema::kTenantDomainsId, /*asc=*/true)) {
        result.push_back(RowFromKeyValueTable(row));
    }
    return result;
}

std::optional<TenantDomainRow> TenantDomains::ActivePrimary(
    Transaction& transaction, int64_t tenantId) const {
    for (const TenantDomainRow& row : ListByTenant(transaction, tenantId)) {
        if (row.isPrimary && row.status == DbSchema::kDomainStatusActive) {
            return row;
        }
    }
    return std::nullopt;
}

void TenantDomains::SetStatus(Transaction& transaction, int64_t id, std::string_view status,
    std::string_view statusDetail) {
    if (!LookupById(transaction, id)) {
        throw std::runtime_error("No domain has the id " + StringFromInt(id));
    }
    transaction.RunSqlStatement(
        "UPDATE tenant_domains SET status = $1, status_detail = $2, updated_us = now_us() "
        "WHERE id = $3", status, statusDetail, StringFromInt(id));
}

void TenantDomains::SetPrimary(Transaction& transaction, int64_t id) {
    const std::optional<TenantDomainRow> row = LookupById(transaction, id);
    if (!row) {
        throw std::runtime_error("No domain has the id " + StringFromInt(id));
    }
    if (row->status != DbSchema::kDomainStatusActive) {
        throw std::runtime_error("Domain '" + row->domain + "' is " + row->status +
            ": only an active one can be the primary");
    }
    if (row->isPrimary) {
        return;
    }
    // The old one first: the index allows one primary at any moment.
    transaction.RunSqlStatement(
        "UPDATE tenant_domains SET is_primary = FALSE, updated_us = now_us() "
        "WHERE tenant_id = $1 AND is_primary", StringFromInt(row->tenantId));
    transaction.RunSqlStatement(
        "UPDATE tenant_domains SET is_primary = TRUE, updated_us = now_us() WHERE id = $1",
        StringFromInt(id));
}

void TenantDomains::Delete(Transaction& transaction, int64_t id) {
    const std::optional<TenantDomainRow> row = LookupById(transaction, id);
    if (!row) {
        return;
    }
    if (row->isPrimary) {
        throw std::runtime_error("Domain '" + row->domain +
            "' is the site's primary: make another the primary before deleting it");
    }
    DbCrud::DeleteRow(transaction, databaseHelper_, DbSchema::kTenantDomainsTable,
        DbSchema::kTenantDomainsId, StringFromInt(id));
}

void TenantDomains::DeleteForProvisioningTenant(Transaction& transaction, int64_t tenantId) {
    transaction.RunSqlStatement(
        "DELETE FROM tenant_domains WHERE tenant_id = "
        "(SELECT id FROM tenants WHERE id = $1 AND status = $2)",
        StringFromInt(tenantId), DbSchema::kTenantStatusProvisioning);
}

}  // namespace TableHelpers
