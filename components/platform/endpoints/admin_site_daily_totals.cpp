#include "endpoints/admin_site_daily_totals.h"

#include <optional>
#include <string>

#include "business_logic/console/site_totals.h"
#include "business_logic/tenancy/control_database.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/permissions.h"
#include "endpoints/console_operator.h"
#include "endpoints/console_route.h"
#include "endpoints/endpoint_auth_helper.h"
#include "util/clock.h"
#include "util/error_response.h"
#include "util/logging.h"

namespace Endpoints {
namespace {

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/admin/site_daily_totals")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostAdminSiteDailyTotals);
                });
    }
} g_setupRouting;

}  // namespace

void PostAdminSiteDailyTotals(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    bool allowed = false;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        allowed = helper.RequirePermission(
            transaction, DbSchema::kPermissionRunScheduledJobs, resp);
    });
    if (!allowed || !RequirePlatformSite(helper, resp)) return;

    const auto control = helper.GetService<Tenancy::ControlAccess>();
    const auto resolver = helper.App().GetTenantResolver();
    const auto registry = helper.App().GetTenantResourceRegistry();
    const auto sites = resolver ? resolver->ListActive() : std::nullopt;
    if (!control || !control->transactionProvider || !registry || !sites) {
        resp = ConsoleProblem(
            503, "The sites can't be counted on this server.", "console_unavailable");
        return;
    }
    const auto registered = helper.GetService<SiteTotals::Settings>();
    const SiteTotals::Settings settings = registered ? *registered : SiteTotals::Settings{};

    const SiteTotals::Day yesterday = SiteTotals::DayBefore(Util::NowUs(), settings.timeZone);
    std::optional<SiteTotals::Day> day = yesterday;
    if (const std::string asked = ConsoleBodyText(req, "day"); !asked.empty()) {
        day = SiteTotals::ReadDay(asked, settings.timeZone);
    }
    if (!day || day->startUs > yesterday.startUs) {
        resp = ErrorResponse::ValidationError(
            "Give a day that's over, written like 2026-12-24.", "day");
        return;
    }
    const SiteTotals::Result result = SiteTotals::CountSites(*control, *sites,
        [&](const Tenancy::TenantContext& site) -> TransactionProviderPtr {
            const Tenancy::TenantResourcesPtr resources = registry->GetOrCreate(site);
            return resources ? resources->transactionProvider : nullptr;
        },
        *day, settings);
    LogInfo() << "[site_totals] event=counted day=" << day->date << " sites_counted="
              << result.sitesCounted << " sites_failed=" << result.sitesFailed << "\n";
    resp = ConsoleJson({
        {"day", day->date},
        {"sites_counted", result.sitesCounted},
        {"sites_failed", result.sitesFailed},
    });
}

}  // namespace Endpoints
