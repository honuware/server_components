#include "robots_and_sitemap.h"

#include <exception>
#include <functional>
#include <string>
#include <vector>

#include "endpoint_auth_helper.h"
#include "site_info.h"
#include "web_app.h"
#include "business_logic/branding/page_head.h"
#include "business_logic/branding/site_index.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/json_value.h"

namespace Endpoints {

namespace {

// A crawler reads these rarely; an hour keeps them cheap and still current.
constexpr const char* kIndexCacheControl = "public, max-age=3600";

using Builder = std::function<std::string(WebApp&, EndpointAuthHelper&)>;

void HandleGet(WebApp* webApp, const crow::request& req, crow::response& resp,
               const char* contentType, const Builder& build) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        const std::string body = build(*webApp, endpointAuthHelper);
        resp.code = 200;
        resp.set_header("Content-Type", contentType);
        resp.set_header("Cache-Control", kIndexCacheControl);
        resp.set_header("Vary", "X-Honuware-Site");
        resp.write(body);
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

// "https://studio.test", or empty when the site has no address yet.
std::string SiteOrigin(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper) {
    Branding::CachedAnswer siteInfo =
        GetCachedSiteInfo(webApp, endpointAuthHelper, /*fresh=*/false);
    const Json::Value info = Json::Value::FromText(siteInfo.body);
    const Json::Value* websiteUrl = nullptr;
    if (!info.HasChild("website_url", &websiteUrl) || !websiteUrl->Is<std::string>()) {
        return std::string();
    }
    return Branding::OriginOf(websiteUrl->Get<std::string>());
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/robots.txt")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp, "text/plain; charset=utf-8", &GetRobotsTxt);
                });
        CROW_ROUTE(webApp->GetApp(), "/sitemap.xml")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp, "application/xml; charset=utf-8", &GetSitemapXml);
                });
    }
} g_setupRouting;

}  // namespace

std::string GetRobotsTxt(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper) {
    const std::string origin = SiteOrigin(webApp, endpointAuthHelper);
    return Branding::RenderRobotsTxt(
        Branding::RegisteredSiteIndex().privatePaths,
        origin.empty() ? std::string() : origin + "/sitemap.xml");
}

std::string GetSitemapXml(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper) {
    const std::string origin = SiteOrigin(webApp, endpointAuthHelper);
    std::vector<std::string> pages;
    const Branding::SiteIndexSource& source = Branding::RegisteredSiteIndex();
    if (source.pages && !origin.empty()) {
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
            [&](Transaction& transaction) {
                pages = source.pages(transaction, endpointAuthHelper.GetDatabaseHelper());
            });
    }
    return Branding::RenderSitemapXml(origin, pages);
}

}  // namespace Endpoints
