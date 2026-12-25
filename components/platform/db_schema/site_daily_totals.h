#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

// Each site's totals for each day, counted once a night. In the control database
// only (MakeControlDatabaseInfo). A row is a number under a name the code gave it:
// nothing here names a person, or could.
inline constexpr std::string_view kSiteDailyTotalsTable = "site_daily_totals";
inline constexpr std::string_view kSiteDailyTotalsId = "id";
inline constexpr std::string_view kSiteDailyTotalsTenantId = "tenant_id";
inline constexpr std::string_view kSiteDailyTotalsDay = "day";
// As SiteTotals::IsMetricName wants it: "new_people", "sales_cents:usd".
inline constexpr std::string_view kSiteDailyTotalsMetric = "metric";
inline constexpr std::string_view kSiteDailyTotalsValue = "value";
inline constexpr std::string_view kSiteDailyTotalsOnce = "site_daily_totals_once";

void MakeSiteDailyTotalsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
