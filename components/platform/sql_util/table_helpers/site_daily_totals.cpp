#include "site_daily_totals.h"

#include "util/types.h"

namespace TableHelpers {

void SiteDailyTotals::Replace(Transaction& transaction, int64_t tenantId, std::string_view day,
    const std::map<std::string, int64_t>& totals) {
    transaction.RunSqlStatement(
        "DELETE FROM site_daily_totals WHERE tenant_id = $1::bigint AND day = $2::date",
        StringFromInt(tenantId), day);
    for (const auto& [metric, value] : totals) {
        Set(transaction, tenantId, day, metric, value);
    }
}

void SiteDailyTotals::Set(Transaction& transaction, int64_t tenantId, std::string_view day,
    std::string_view metric, int64_t value) {
    transaction.RunSqlStatement(
        "INSERT INTO site_daily_totals (tenant_id, day, metric, value) "
        "VALUES ($1::bigint, $2::date, $3, $4::bigint) "
        "ON CONFLICT (tenant_id, day, metric) DO UPDATE SET value = EXCLUDED.value",
        StringFromInt(tenantId), day, metric, StringFromInt(value));
}

std::map<std::string, int64_t> SiteDailyTotals::ForDay(
    Transaction& transaction, int64_t tenantId, std::string_view day) const {
    std::map<std::string, int64_t> totals;
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT metric, value FROM site_daily_totals "
             "WHERE tenant_id = $1::bigint AND day = $2::date",
             StringFromInt(tenantId), day)) {
        totals[row.at("metric")] = std::stoll(row.at("value"));
    }
    return totals;
}

}  // namespace TableHelpers
