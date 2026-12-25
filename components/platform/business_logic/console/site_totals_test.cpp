#include "business_logic/console/site_totals.h"

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/site_daily_totals.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/apart_transaction_provider.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"

namespace SiteTotals {
namespace {

constexpr int64_t kHour = 3600LL * 1'000'000;

struct Night {
    Night(Transaction& transaction, TestDatabaseUtil& database)
        : txn(transaction), testDb(database),
          provider(std::make_shared<ApartTransactionProvider>(transaction)),
          control{database.GetDatabaseHelper(), provider, nullptr} {
        CreateConsoleTables(transaction);
        for (const char* key : {"totals-a", "totals-b"}) {
            TableHelpers::TenantRow row;
            row.siteKey = key;
            row.databaseName = key;
            row.displayName = key;
            row.status = "active";
            row.maxConnections = 1;
            TableHelpers::Tenants(database.GetDatabaseHelper()).Insert(transaction, row);
            Tenancy::TenantContext site;
            site.siteKey = key;
            site.tenantId = std::stoll(transaction.RunSqlStatementReturningOneValue(
                "SELECT id FROM tenants WHERE site_key = $1", std::string(key)));
            sites.push_back(site);
        }
        day = ReadDay("2026-03-10", "UTC").value();
    }
    int64_t Person(const std::string& email, int64_t createdUs) {
        const int64_t id = testDb.AddPerson(txn, email, "Pat", "Secretname", "h");
        txn.RunSqlStatement("UPDATE people SET created_at = $2::bigint WHERE id = $1::bigint",
            std::to_string(id), std::to_string(createdUs));
        return id;
    }
    void Event(int64_t person, const std::string& kind, int64_t whenUs) {
        txn.RunSqlStatement("INSERT INTO auth_events (person_id, kind, ip, user_agent, detail_json, when_us) "
            "VALUES ($1::bigint, $2, '', '', '', $3::bigint)", std::to_string(person), kind,
            std::to_string(whenUs));
    }
    Result Count(const Settings& settings = {}) {
        return CountSites(control, sites,
            [&](const Tenancy::TenantContext&) { return provider; }, day, settings);
    }
    Totals Saved(size_t site) {
        return TableHelpers::SiteDailyTotals().ForDay(txn, sites[site].tenantId, day.date);
    }

    Transaction& txn;
    TestDatabaseUtil& testDb;
    TransactionProviderPtr provider;
    Tenancy::ControlAccess control;
    std::vector<Tenancy::TenantContext> sites;
    Day day;
};

void WithNight(const char* name, const std::function<void(Night&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Night night(transaction, testDb);
        test(night);
    });
}

TEST(SiteDailyTotalsJobTest, ADayIsFromMidnightToMidnightInItsTimeZone) {
    const Day utc = ReadDay("2026-03-10", "UTC").value();
    EXPECT_EQ(utc.date, "2026-03-10");
    EXPECT_EQ(utc.endUs - utc.startUs, 24 * kHour);
    // The clocks go forward in New York on 2026-03-08.
    const Day shortDay = ReadDay("2026-03-08", "America/New_York").value();
    EXPECT_EQ(shortDay.endUs - shortDay.startUs, 23 * kHour);

    // 02:00 UTC on the 10th is still the 9th in New York, so the last whole day is the 8th.
    EXPECT_EQ(DayBefore(utc.startUs + 2 * kHour, "UTC").date, "2026-03-09");
    EXPECT_EQ(DayBefore(utc.startUs + 2 * kHour, "America/New_York").date, "2026-03-08");
    for (const char* bad : {"", "2026-13-01", "2026-02-30", "2026/03/10", "26-03-10", "2026-3-100"}) {
        EXPECT_FALSE(ReadDay(bad, "UTC")) << bad;
    }
}

TEST(SiteDailyTotalsJobTest, OnlyAPlainWordNamesATotal) {
    for (const char* good : {"people", "sales_cents", "sales:card", "a1"}) {
        EXPECT_TRUE(IsMetricName(good)) << good;
    }
    for (const std::string& bad : {std::string(), std::string("Pat"), std::string("a b"),
             std::string("pat@example.com"), std::string("1a"), std::string(65, 'a')}) {
        EXPECT_FALSE(IsMetricName(bad)) << bad;
    }
}

TEST(SiteDailyTotalsJobTest, CountsPeopleAndSignInsAndLeavesOutAccountsThatArent) {
    WithNight("TotalsCount", [](Night& night) {
        const Totals before = CountFrameworkTotals(night.txn, night.day);
        const int64_t during = night.day.startUs + kHour;
        const int64_t old = night.Person("old@example.com", night.day.startUs - 1);
        night.Person("new@example.com", night.day.startUs);
        night.Person("later@example.com", night.day.endUs);
        night.Person("gone@merged.invalid", during);
        const int64_t support = TableHelpers::People(night.testDb.GetDatabaseHelper())
            .EnsureSupportPerson(night.txn);
        night.txn.RunSqlStatement("UPDATE people SET created_at = $2::bigint WHERE id = $1::bigint",
            std::to_string(support), std::to_string(during));
        night.Event(old, "login_success", during);
        night.Event(old, "login_success", during + 1);
        night.Event(old, "login_success", night.day.endUs);
        night.Event(old, "login_failure", during);
        night.Event(support, "login_success", during);

        const Totals after = CountFrameworkTotals(night.txn, night.day);
        EXPECT_EQ(after.at("people") - before.at("people"), 2);
        EXPECT_EQ(after.at("new_people") - before.at("new_people"), 1);
        EXPECT_EQ(after.at("sign_ins") - before.at("sign_ins"), 2);
        EXPECT_GT(after.at("database_bytes"), 0);
        EXPECT_FALSE(after.contains(std::string(kEmailsSent)))
            << "the framework keeps no record of them";
    });
}

TEST(SiteDailyTotalsJobTest, SavesOnlyNumbersUnderKnownNames) {
    WithNight("TotalsSaved", [](Night& night) {
        night.Person("private@example.com", night.day.startUs);
        Settings settings;
        settings.counters.push_back([](Transaction& transaction, const Day&) {
            return Totals{{"active_memberships",
                std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT 7"))}};
        });
        const Result result = night.Count(settings);
        EXPECT_EQ(result.sitesCounted, 2);
        EXPECT_EQ(result.sitesFailed, 0);
        const Totals saved = night.Saved(0);
        EXPECT_EQ(saved.at("active_memberships"), 7);
        EXPECT_EQ(saved.size(), 5u);
        const std::string rows = night.txn.RunSqlStatementReturningOneValue(
            "SELECT string_agg(t::text, ' ') FROM site_daily_totals t");
        for (const char* text : {"private", "example.com", "Pat", "Secretname"}) {
            EXPECT_EQ(rows.find(text), std::string::npos) << text;
        }
    });
}

TEST(SiteDailyTotalsJobTest, RunAgainReplacesTheDay) {
    WithNight("TotalsAgain", [](Night& night) {
        int64_t value = 1;
        Settings settings;
        settings.counters.push_back([&](Transaction&, const Day&) {
            return value == 1 ? Totals{{"sales", 1}, {"refunds", 1}} : Totals{{"sales", 2}};
        });
        night.Count(settings);
        EXPECT_EQ(night.Saved(0).at("refunds"), 1);
        value = 2;
        night.Count(settings);
        EXPECT_EQ(night.Saved(0).at("sales"), 2);
        EXPECT_FALSE(night.Saved(0).contains("refunds"));
    });
}

TEST(SiteDailyTotalsJobTest, OneSitesFailureIsRecordedAndTheRestAreCounted) {
    WithNight("TotalsFailure", [](Night& night) {
        night.Count();
        const Result result = CountSites(night.control, night.sites,
            [&](const Tenancy::TenantContext& site) {
                return site.siteKey == "totals-a" ? nullptr : night.provider;
            }, night.day, {});
        EXPECT_EQ(result.sitesCounted, 1);
        EXPECT_EQ(result.sitesFailed, 1);
        EXPECT_EQ(night.Saved(0).at("count_failed"), 1);
        EXPECT_TRUE(night.Saved(0).contains("people")) << "the earlier count stays";
        EXPECT_FALSE(night.Saved(1).contains("count_failed"));
        night.Count();
        EXPECT_FALSE(night.Saved(0).contains("count_failed"));
    });
}

TEST(SiteDailyTotalsJobTest, ACounterCantWriteOrNameATotalAfterSomeoneOrTwice) {
    WithNight("TotalsRules", [](Night& night) {
        const std::string people =
            night.txn.RunSqlStatementReturningOneValue("SELECT COUNT(*) FROM people");
        for (const Counter& bad : {
                 Counter([](Transaction& transaction, const Day&) {
                     transaction.RunSqlStatement("DELETE FROM people");
                     return Totals{};
                 }),
                 Counter([](Transaction&, const Day&) { return Totals{{"pat@example.com", 1}}; }),
                 Counter([](Transaction&, const Day&) { return Totals{{"people", 1}}; })}) {
            Settings settings;
            settings.counters.push_back(bad);
            EXPECT_EQ(night.Count(settings).sitesFailed, 2);
        }
        EXPECT_EQ(night.txn.RunSqlStatementReturningOneValue("SELECT COUNT(*) FROM people"), people);
        EXPECT_EQ(night.Saved(0), (Totals{{"count_failed", 1}}));
    });
}

}  // namespace
}  // namespace SiteTotals
