#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/tenancy/control_database.h"
#include "business_logic/tenancy/tenant_context.h"
#include "sql_util/database_access/transaction.h"

namespace SiteTotals {

// The nightly totals of every site, kept in the control database so that a report
// of all of them opens none. A total is a whole number under a name the code gave
// it: no name, address or row leaves a client's database.

// The day being counted, in the deployment's time zone.
struct Day {
    std::string date;      // "2026-12-24"
    int64_t startUs = 0;
    int64_t endUs = 0;     // the start of the next day
};

using Totals = std::map<std::string, int64_t>;

// What the framework counts.
inline constexpr std::string_view kPeople = "people";           // at the day's end
inline constexpr std::string_view kNewPeople = "new_people";    // added that day
inline constexpr std::string_view kSignIns = "sign_ins";        // successful ones, that day
// When the site was counted, not at the day's end: PostgreSQL keeps no history.
inline constexpr std::string_view kDatabaseBytes = "database_bytes";
// The name for emails sent that day. The framework keeps no record of them, so
// only an app that does counts them, under this.
inline constexpr std::string_view kEmailsSent = "emails_sent";
// 1 when the last try at the day failed. The totals of an earlier try stay.
inline constexpr std::string_view kCountFailed = "count_failed";

// Whether a total may have this name: lower-case letters, digits, underscores and
// colons, from a letter, up to 64. An address or a person's name can't be one.
bool IsMetricName(std::string_view name);

// Counts something more in a site's database: an app's own totals (active
// memberships, sales). It gets the site's open, read-only transaction and may open
// no other. Give counts and sums only.
using Counter = std::function<Totals(Transaction&, const Day&)>;

// What an app registers with WebApp::SetService to add its own.
struct Settings {
    // An IANA name: whose midnight a day starts at, for every site alike.
    std::string timeZone = "UTC";
    std::vector<Counter> counters;
};

// The framework's own totals of a site.
Totals CountFrameworkTotals(Transaction& transaction, const Day& day);

// The day before `nowUs` in the time zone: the last whole one.
Day DayBefore(int64_t nowUs, const std::string& timeZone);
// The day written "2026-12-24"; std::nullopt when it isn't one.
std::optional<Day> ReadDay(std::string_view date, const std::string& timeZone);

struct Result {
    int64_t sitesCounted = 0;
    int64_t sitesFailed = 0;
};

// A site's own connections; null when it can't be opened.
using OpenSite = std::function<TransactionProviderPtr(const Tenancy::TenantContext&)>;

// Counts each site, in one short read-only transaction each, and saves its totals
// for the day in place of any it had. A site that fails is logged and marked
// (kCountFailed) and the rest are still counted. Call it with no transaction open.
Result CountSites(const Tenancy::ControlAccess& control,
    const std::vector<Tenancy::TenantContext>& sites, const OpenSite& openSite,
    const Day& day, const Settings& settings);

}  // namespace SiteTotals
