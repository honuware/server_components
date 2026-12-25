#include "endpoints/support_sign_in.h"

#include <algorithm>
#include <optional>
#include <string>

#include "business_logic/auth/proxy_trust.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/session.h"
#include "business_logic/console/support_sign_in.h"
#include "business_logic/tenancy/control_database.h"
#include "business_logic/tenancy/platform_site.h"
#include "endpoints/console_operator.h"
#include "endpoints/console_route.h"
#include "endpoints/endpoint_auth_helper.h"
#include "util/logging.h"

namespace Endpoints {
namespace {

// The port the operator's own address has, when this isn't production: there, every
// site is http://<site>.localhost on one port.
std::optional<std::string> DevelopmentPort(const crow::request& req) {
    if (Auth::ServerConfig::GetInstance().IsProdMode()) return std::nullopt;
    const std::string host = req.get_header_value("Host");
    const size_t colon = host.rfind(':');
    const std::string port = colon == std::string::npos ? "" : host.substr(colon + 1);
    const bool isNumber = port.size() <= 5 && std::all_of(
        port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; });
    return isNumber ? port : "";
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/platform/support_sign_ins")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostPlatformSupportSignIn);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/support/sign_in")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostSupportSignIn);
                });
    }
} g_setupRouting;

}  // namespace

void PostPlatformSupportSignIn(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    const auto person = RequireConsoleOperator(helper, resp);
    if (!person) return;
    const Console::SupportLink link = Console::CreateSupportLink(
        *helper.GetService<Tenancy::ControlAccess>(), Tenancy::ReadPlatformSiteKey(),
        ConsoleBodyText(req, "site_key"), ConsoleBodyText(req, "reason"),
        {person->personId, person->name}, DevelopmentPort(req));
    switch (link.problem) {
        case Console::SupportLink::Problem::None:
            resp = ConsoleJson({{"url", link.url}, {"expires_us", link.expiresUs}});
            return;
        case Console::SupportLink::Problem::BadReason:
            resp = ConsoleProblem(400, "Say why, in 10 to 500 characters.",
                "support_reason_needed", {{"field", "reason"}});
            return;
        case Console::SupportLink::Problem::UnknownSite:
            resp = ConsoleProblem(404, "There's no such active site.", "unknown_site");
            return;
        case Console::SupportLink::Problem::PlatformSite:
            resp = ConsoleProblem(400, "This is the platform's own site: you're signed in to it.",
                "support_platform_site");
            return;
        case Console::SupportLink::Problem::NoAddress:
            resp = ConsoleProblem(409, "That site has no address that works yet.",
                "site_has_no_address");
            return;
    }
}

void PostSupportSignIn(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    const auto unknown = [&] {
        resp = ConsoleProblem(404, "That link doesn't work. Open the site from the console again.",
            "support_link_unknown");
    };
    const auto control = helper.GetService<Tenancy::ControlAccess>();
    const std::string token = ConsoleBodyText(req, "token");
    const Tenancy::TenantContext& site = helper.GetTenantContext();
    if (!control || !control->transactionProvider || token.empty() ||
        helper.App().GetTenancyMode() != Tenancy::TenancyMode::Control) {
        unknown();
        return;
    }
    const Console::SupportVisit visit = Console::UseSupportToken(*control, site.tenantId, token);
    switch (visit.problem) {
        case Console::SupportVisit::Problem::None:
            break;
        case Console::SupportVisit::Problem::Unknown:
            unknown();
            return;
        case Console::SupportVisit::Problem::Used:
            resp = ConsoleProblem(410,
                "That link was already used. Open the site from the console again.",
                "support_link_used");
            return;
        case Console::SupportVisit::Problem::Expired:
            resp = ConsoleProblem(410,
                "That link has run out. Open the site from the console again.",
                "support_link_expired");
            return;
    }
    try {
        helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
            Console::OpenSupportSession(transaction, helper.GetDatabaseHelper(), visit,
                Auth::ResolveClientIp(req), req.get_header_value("User-Agent"));
            helper.GetSession().InitializeFromSupport(transaction, helper.GetSecretsHelper(),
                visit.sessionToken, helper.GetCookieManager(), visit.lifetimeUs);
        });
    } catch (const std::exception& e) {
        // The record says it started, so it says it ended too.
        LogError() << "[support] event=session_failed site_key=\"" << site.siteKey
                   << "\" error=\"" << e.what() << "\"\n";
        Console::RecordSupportEnded(*control, site.tenantId, visit.sessionToken);
        throw;
    }
    resp = ConsoleJson({{"until_us", visit.untilUs}});
}

}  // namespace Endpoints
