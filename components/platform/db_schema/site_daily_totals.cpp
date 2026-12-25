#include "site_daily_totals.h"

#include "tenants.h"

namespace DbSchema {

void MakeSiteDailyTotalsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kSiteDailyTotalsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kSiteDailyTotalsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnForeignKeyRef(kTenantsTable, kTenantsId, table, kSiteDailyTotalsTenantId);
    databaseInfo.AddColumnSimple(table, kSiteDailyTotalsDay, DB_TYPE_DATE);
    databaseInfo.AddColumnSimple(table, kSiteDailyTotalsMetric, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kSiteDailyTotalsValue, DB_TYPE_BIGINT);
    databaseInfo.AddNamedUniqueConstraint(table, kSiteDailyTotalsOnce,
        kSiteDailyTotalsTenantId, kSiteDailyTotalsDay, kSiteDailyTotalsMetric);
}

}  // namespace DbSchema
