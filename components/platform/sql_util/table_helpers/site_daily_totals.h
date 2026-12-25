#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "sql_util/database_access/transaction.h"

namespace TableHelpers {

// The control database's `site_daily_totals` (db_schema/site_daily_totals.h).
// A day is written as "2026-12-24".
class SiteDailyTotals {
public:
    // Makes these the site's totals for the day, in place of any it had.
    void Replace(Transaction& transaction, int64_t tenantId, std::string_view day,
        const std::map<std::string, int64_t>& totals);

    // Sets one, leaving the day's others.
    void Set(Transaction& transaction, int64_t tenantId, std::string_view day,
        std::string_view metric, int64_t value);

    // The site's totals for the day; empty when it wasn't counted.
    std::map<std::string, int64_t> ForDay(
        Transaction& transaction, int64_t tenantId, std::string_view day) const;
};

}  // namespace TableHelpers
