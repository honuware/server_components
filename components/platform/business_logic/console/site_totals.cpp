#include "site_totals.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>

#include "db_schema/auth_events.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/site_daily_totals.h"
#include "util/date_time_util.h"
#include "util/logging.h"

namespace SiteTotals {
namespace {

constexpr int64_t kDayUs = 24LL * 3600 * 1'000'000;

// People, and not the accounts that aren't: support, a merged-away duplicate, and
// the scheduler's own.
std::string IsAPersonSql() {
    return TableHelpers::NotSupportPersonSql("p.email") +
        " AND p.email NOT LIKE '%@merged.invalid' AND NOT EXISTS ("
        "SELECT 1 FROM role_assignments a JOIN roles r ON r.id = a.role_id "
        "WHERE a.person_id = p.id AND r.name = 'scheduler')";
}

int64_t Number(Transaction& transaction, const std::string& sql) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(sql));
}

template <class... Args>
int64_t Number(Transaction& transaction, const std::string& sql, Args&&... args) {
    return std::stoll(
        transaction.RunSqlStatementReturningOneValue(sql, std::forward<Args>(args)...));
}

// The day whose UTC midnight this is, wherever it is.
Day FromDateToken(int64_t tokenUs, const std::string& timeZone) {
    const std::chrono::year_month_day date{std::chrono::floor<std::chrono::days>(
        std::chrono::sys_time<std::chrono::microseconds>(std::chrono::microseconds(tokenUs)))};
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02u-%02u", static_cast<int>(date.year()),
        static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()));
    return Day{text, DateTimeUtil::CalendarDateWallClockToUs(tokenUs, 0, timeZone),
        DateTimeUtil::CalendarDateWallClockToUs(tokenUs + kDayUs, 0, timeZone)};
}

Totals CountSite(
    TransactionProvider& provider, const Day& day, const std::vector<Counter>& counters) {
    Totals totals;
    provider.RunInTransaction([&](Transaction& transaction) {
        transaction.RunSqlStatement("SET TRANSACTION READ ONLY");
        // A site's own requests wait for this when it has one connection.
        transaction.RunSqlStatement("SET LOCAL statement_timeout = '20s'");
        totals = CountFrameworkTotals(transaction, day);
        for (const Counter& counter : counters) {
            for (const auto& [metric, value] : counter(transaction, day)) {
                if (!IsMetricName(metric)) {
                    throw std::invalid_argument("A total's name isn't one IsMetricName takes");
                }
                if (!totals.emplace(metric, value).second) {
                    throw std::invalid_argument("Two totals are named " + metric);
                }
            }
        }
    });
    return totals;
}

}  // namespace

bool IsMetricName(std::string_view name) {
    return !name.empty() && name.size() <= 64 && name.front() >= 'a' && name.front() <= 'z' &&
        std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ':';
        });
}

Totals CountFrameworkTotals(Transaction& transaction, const Day& day) {
    const std::string start = StringFromInt(day.startUs);
    const std::string end = StringFromInt(day.endUs);
    Totals totals;
    totals[std::string(kPeople)] = Number(transaction,
        "SELECT COUNT(*) FROM people p WHERE p.created_at < $1::bigint AND " + IsAPersonSql(), end);
    totals[std::string(kNewPeople)] = Number(transaction,
        "SELECT COUNT(*) FROM people p WHERE p.created_at >= $1::bigint "
        "AND p.created_at < $2::bigint AND " + IsAPersonSql(), start, end);
    totals[std::string(kSignIns)] = Number(transaction,
        "SELECT COUNT(*) FROM auth_events e JOIN people p ON p.id = e.person_id "
        "WHERE e.kind = $3 AND e.when_us >= $1::bigint AND e.when_us < $2::bigint AND " +
            IsAPersonSql(), start, end, DbSchema::kAuthEventsKindLoginSuccess);
    totals[std::string(kDatabaseBytes)] =
        Number(transaction, "SELECT pg_database_size(current_database())");
    return totals;
}

Day DayBefore(int64_t nowUs, const std::string& timeZone) {
    return FromDateToken(DateTimeUtil::LocalDateTokenUs(nowUs, timeZone) - kDayUs, timeZone);
}

std::optional<Day> ReadDay(std::string_view date, const std::string& timeZone) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return std::nullopt;
    for (size_t i = 0; i < date.size(); ++i) {
        if (i != 4 && i != 7 && (date[i] < '0' || date[i] > '9')) return std::nullopt;
    }
    const auto number = [&](size_t at, size_t length) {
        return std::stoi(std::string(date.substr(at, length)));
    };
    const std::chrono::year_month_day read{std::chrono::year(number(0, 4)),
        std::chrono::month(static_cast<unsigned>(number(5, 2))),
        std::chrono::day(static_cast<unsigned>(number(8, 2)))};
    if (!read.ok() || number(0, 4) < 1971) return std::nullopt;
    return FromDateToken(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::sys_days(read).time_since_epoch()).count(), timeZone);
}

Result CountSites(const Tenancy::ControlAccess& control,
    const std::vector<Tenancy::TenantContext>& sites, const OpenSite& openSite,
    const Day& day, const Settings& settings) {
    Result result;
    TableHelpers::SiteDailyTotals saved;
    for (const Tenancy::TenantContext& site : sites) {
        try {
            const TransactionProviderPtr provider = openSite(site);
            if (!provider) throw std::runtime_error("its database can't be opened");
            const Totals totals = CountSite(*provider, day, settings.counters);
            control.transactionProvider->RunInTransaction([&](Transaction& transaction) {
                saved.Replace(transaction, site.tenantId, day.date, totals);
            });
            ++result.sitesCounted;
            continue;
        } catch (const std::exception& e) {
            LogError() << "[site_totals] event=site_failed site_key=\"" << site.siteKey
                       << "\" day=" << day.date << " error=\"" << e.what() << "\"\n";
        }
        ++result.sitesFailed;
        try {
            control.transactionProvider->RunInTransaction([&](Transaction& transaction) {
                saved.Set(transaction, site.tenantId, day.date, kCountFailed, 1);
            });
        } catch (const std::exception& e) {
            LogError() << "[site_totals] event=failure_not_saved site_key=\"" << site.siteKey
                       << "\" error=\"" << e.what() << "\"\n";
        }
    }
    return result;
}

}  // namespace SiteTotals
