#include "tenants.h"

#include <stdexcept>
#include <string>

#include "db_schema/tenants.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {
namespace {

TenantRow RowFromKeyValueTable(const KeyValueTable& row) {
    TenantRow result;
    result.id = std::stoll(row.at(std::string(DbSchema::kTenantsId)));
    result.siteKey = row.at(std::string(DbSchema::kTenantsSiteKey));
    result.databaseName = row.at(std::string(DbSchema::kTenantsDatabaseName));
    result.displayName = row.at(std::string(DbSchema::kTenantsDisplayName));
    result.status = row.at(std::string(DbSchema::kTenantsStatus));
    result.maxConnections =
        std::stoll(row.at(std::string(DbSchema::kTenantsMaxConnections)));
    // A running server must find its sites in a control database that hasn't been
    // brought up to date yet, and so has no such column.
    const auto before = row.find(std::string(DbSchema::kTenantsStatusBeforeSetup));
    if (before != row.end()) {
        result.statusBeforeSetup = before->second;
    }
    return result;
}

}  // namespace

Tenants::Tenants(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t Tenants::Insert(Transaction& transaction, const TenantRow& row) {
    KeyValueTable kv = {
        {std::string(DbSchema::kTenantsSiteKey), row.siteKey},
        {std::string(DbSchema::kTenantsDatabaseName), row.databaseName},
        {std::string(DbSchema::kTenantsDisplayName), row.displayName},
    };
    // Leave status / max_connections unset so the column defaults apply unless
    // the caller supplied non-default values.
    if (!row.status.empty()) {
        kv[std::string(DbSchema::kTenantsStatus)] = row.status;
    }
    if (row.maxConnections > 0) {
        kv[std::string(DbSchema::kTenantsMaxConnections)] =
            StringFromInt(row.maxConnections);
    }
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kTenantsTable, kv);
}

void Tenants::DeleteProvisioning(Transaction& transaction, int64_t id) {
    transaction.RunSqlStatement("DELETE FROM tenants WHERE id = $1 AND status = $2",
        StringFromInt(id), DbSchema::kTenantStatusProvisioning);
}

std::optional<TenantRow> Tenants::LookupBySiteKey(
    Transaction& transaction, std::string_view siteKey) const {
    KeyValueTable row = DbCrud::LookupRowByValue(
        transaction, databaseHelper_,
        DbSchema::kTenantsTable, DbSchema::kTenantsSiteKey, siteKey);
    if (row.empty()) {
        return std::nullopt;
    }
    return RowFromKeyValueTable(row);
}

std::optional<TenantRow> Tenants::LookupById(Transaction& transaction, int64_t id) const {
    KeyValueTable row = DbCrud::LookupRowByValue(transaction, databaseHelper_,
        DbSchema::kTenantsTable, DbSchema::kTenantsId, StringFromInt(id));
    if (row.empty()) {
        return std::nullopt;
    }
    return RowFromKeyValueTable(row);
}

std::optional<TenantRow> Tenants::LookupByDatabaseName(
    Transaction& transaction, std::string_view databaseName) const {
    KeyValueTable row = DbCrud::LookupRowByValue(
        transaction, databaseHelper_,
        DbSchema::kTenantsTable, DbSchema::kTenantsDatabaseName, databaseName);
    if (row.empty()) {
        return std::nullopt;
    }
    return RowFromKeyValueTable(row);
}

std::vector<TenantRow> Tenants::ListAll(Transaction& transaction) const {
    std::vector<TenantRow> result;
    for (const KeyValueTable& row :
         transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT * FROM tenants ORDER BY id")) {
        result.push_back(RowFromKeyValueTable(row));
    }
    return result;
}

std::vector<TenantRow> Tenants::ListActive(Transaction& transaction) const {
    KeyValueTable filter = {
        {std::string(DbSchema::kTenantsStatus),
         std::string(DbSchema::kTenantStatusActive)},
    };
    KeyValueTableArray rows = DbCrud::GetRowsByValuesWithOrderBy(
        transaction, databaseHelper_, DbSchema::kTenantsTable,
        filter, DbSchema::kTenantsId, /*asc=*/true);
    std::vector<TenantRow> result;
    result.reserve(rows.size());
    for (const KeyValueTable& row : rows) {
        result.push_back(RowFromKeyValueTable(row));
    }
    return result;
}

void Tenants::SetColumn(Transaction& transaction, std::string_view siteKey,
    std::string_view column, std::string_view value) {
    // Not DbCrud::UpdateRow: that takes a value of "now_us()" for the SQL
    // expression in every column, and a display name is whatever was typed.
    transaction.RunSqlStatement(
        "UPDATE tenants SET " + std::string(column) +
            " = $1, updated_us = now_us() WHERE site_key = $2",
        value, siteKey);
}

void Tenants::SetStatus(
    Transaction& transaction, std::string_view siteKey, std::string_view status) {
    SetColumn(transaction, siteKey, DbSchema::kTenantsStatus, status);
}

void Tenants::BeginSetup(Transaction& transaction, std::string_view siteKey) {
    transaction.RunSqlStatement(
        "UPDATE tenants SET status_before_setup = status, status = $1, updated_us = now_us() "
        "WHERE site_key = $2 AND status <> $3",
        DbSchema::kTenantStatusProvisioning, siteKey, DbSchema::kTenantStatusProvisioning);
}

void Tenants::FinishSetup(
    Transaction& transaction, std::string_view siteKey, std::string_view status) {
    transaction.RunSqlStatement(
        "UPDATE tenants SET status = $1, status_before_setup = '', updated_us = now_us() "
        "WHERE site_key = $2", status, siteKey);
}

void Tenants::SetDisplayName(
    Transaction& transaction, std::string_view siteKey, std::string_view displayName) {
    SetColumn(transaction, siteKey, DbSchema::kTenantsDisplayName, displayName);
}

void Tenants::SetMaxConnections(
    Transaction& transaction, std::string_view siteKey, int64_t maxConnections) {
    if (maxConnections < 1) {
        throw std::invalid_argument("A site needs at least 1 connection");
    }
    SetColumn(transaction, siteKey, DbSchema::kTenantsMaxConnections,
        StringFromInt(maxConnections));
}

}  // namespace TableHelpers
