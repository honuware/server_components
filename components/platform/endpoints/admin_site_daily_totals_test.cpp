#include "endpoints/admin_site_daily_totals.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "business_logic/console/site_totals.h"
#include "endpoints/console_test_helper.h"

namespace Endpoints {
namespace {

constexpr const char* kPath = "admin/site_daily_totals";

TEST(AdminSiteDailyTotalsTest, OnlyThePlatformsOwnSchedulerRunsIt) {
    WithConsole("SiteDailyTotalsWho", [](ConsoleDeployment& server) {
        EXPECT_EQ(server.Post("platform", kPath).code, 401);
        server.SignIn("platform", "member@example.com");
        EXPECT_EQ(server.Post("platform", kPath).code, 403);
        server.SignIn("one", "jobs@example.com");
        server.helper.GrantPermissionToPerson(
            server.clientTxn, server.person, "run_scheduled_jobs");
        const auto clients = server.Post("one", kPath);
        EXPECT_EQ(clients.code, 403);
        EXPECT_EQ(clients.Problem(), "not_platform_site");
        EXPECT_EQ(server.Control("SELECT COUNT(*) FROM site_daily_totals"), "0");
    });
}

TEST(AdminSiteDailyTotalsTest, CountsEverySiteForYesterdayOrTheDayAsked) {
    WithConsole("SiteDailyTotalsRun", [](ConsoleDeployment& server) {
        auto settings = std::make_shared<SiteTotals::Settings>();
        settings->counters.push_back([](Transaction&, const SiteTotals::Day&) {
            return SiteTotals::Totals{{"active_memberships", 4}};
        });
        server.helper.GetWebApp().SetService(settings);
        // The registry's own count of active sites: the platform's database may
        // hold rows of its own.
        const int64_t sites =
            std::stoll(server.Control("SELECT COUNT(*) FROM tenants WHERE status = 'active'"));
        server.SignIn("platform", "jobs@example.com");
        server.helper.GrantPermissionToPerson(
            server.platformTxn, server.person, "run_scheduled_jobs");

        const auto yesterday = server.Post("platform", kPath, "");
        ASSERT_EQ(yesterday.code, 200) << yesterday.body;
        EXPECT_EQ(yesterday.json["day"].Get<std::string>(),
            SiteTotals::DayBefore(Util::NowUs(), "UTC").date);
        EXPECT_EQ(yesterday.json["sites_counted"].Get<int64_t>(), sites);
        EXPECT_EQ(yesterday.json["sites_failed"].Get<int64_t>(), 0);
        EXPECT_EQ(server.Control("SELECT COUNT(*) FROM site_daily_totals "
            "WHERE metric = 'active_memberships' AND value = 4"), std::to_string(sites));

        const auto asked = server.Post("platform", kPath, R"({"day":"2026-01-02"})");
        ASSERT_EQ(asked.code, 200) << asked.body;
        EXPECT_EQ(asked.json["day"].Get<std::string>(), "2026-01-02");
        for (const char* bad : {R"({"day":"soon"})", R"({"day":"2999-01-01"})"}) {
            EXPECT_EQ(server.Post("platform", kPath, bad).code, 400) << bad;
        }
        server.helper.GetWebApp().SetService<Tenancy::ControlAccess>(nullptr);
        EXPECT_EQ(server.Post("platform", kPath).code, 503);
    });
}

}  // namespace
}  // namespace Endpoints
