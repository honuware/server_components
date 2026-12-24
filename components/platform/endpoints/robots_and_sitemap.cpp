#include "robots_and_sitemap.h"

#include <exception>
#include <functional>
#include <string>
#include <vector>

#include "business_logic/tenancy/tenant_header.h"
#include "endpoint_auth_helper.h"
#include "site_info.h"
#include "web_app.h"
#include "business_logic/branding/page_head.h"
#include "business_logic/branding/site_index.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/json_value.h"
#include "util/logging.h"

namespace Endpoints {

namespace {

// A crawler reads these rarely; an hour keeps them cheap and still current.
constexpr const char* kIndexCacheControl = "public, max-age=3600";

// `complete` starts true; a builder that had to leave something out clears it.
using Builder = std::function<std::string(WebApp&, EndpointAuthHelper&, bool& complete)>;

void HandleGet(WebApp* webApp, const crow::request& req, crow::response& resp,
               const char* contentType, const Builder& build) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        bool complete = true;
        const std::string body = build(*webApp, endpointAuthHelper, complete);
        resp.code = 200;
        resp.set_header("Content-Type", contentType);
        resp.set_header("Cache-Control", complete ? kIndexCacheControl : "no-store");
        resp.set_header("Vary", Tenancy::kSiteVary);
        resp.write(body);
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

// "https://studio.test", or empty when the site has no address yet or has one
// that can't be used.
std::string SiteOrigin(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper) {
    Branding::CachedAnswer siteInfo =
        GetCachedSiteInfo(webApp, endpointAuthHelper, /*fresh=*/false);
    const Json::Value info = Json::Value::FromText(siteInfo.body);
    const Json::Value* websiteUrl = nullptr;
    if (!info.HasChild("website_url", &websiteUrl) || !websiteUrl->Is<std::string>()) {
        return std::string();
    }
    const std::string address = websiteUrl->Get<std::string>();
    const std::string origin = Branding::OriginOf(address);
    if (origin.empty() && !address.empty()) {
        // Not quoted: it could put a line of its own in the log.
        LogWarning() << "robots.txt and sitemap.xml: the site's address has no host, or has a "
                        "control character in it\n";
    }
    return origin;
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/robots.txt")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp, "text/plain; charset=utf-8",
                              [](WebApp& app, EndpointAuthHelper& helper, bool& complete) {
                                  return GetRobotsTxt(app, helper, &complete);
                              });
                });
        CROW_ROUTE(webApp->GetApp(), "/sitemap.xml")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp, "application/xml; charset=utf-8",
                              [](WebApp& app, EndpointAuthHelper& helper, bool&) {
                                  return GetSitemapXml(app, helper);
                              });
                });
    }
} g_setupRouting;

}  // namespace

std::string GetRobotsTxt(
    WebApp& webApp, EndpointAuthHelper& endpointAuthHelper, bool* complete) {
    const Branding::SiteIndexSource& source = Branding::RegisteredSiteIndex();
    const auto leaveOut = [complete](const char* what, const std::exception& e) {
        LogError() << "robots.txt: served without " << what << ": " << e.what() << "\n";
        if (complete != nullptr) {
            *complete = false;
        }
    };
    std::string origin;
    try {
        origin = SiteOrigin(webApp, endpointAuthHelper);
    }
    catch (const std::exception& e) {
        leaveOut("the sitemap's address", e);
    }
    std::vector<Branding::CrawlerRule> crawlerRules;
    if (source.crawlerRules) {
        try {
            endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
                [&](Transaction& transaction) {
                    crawlerRules =
                        source.crawlerRules(transaction, endpointAuthHelper.GetDatabaseHelper());
                });
        }
        catch (const std::exception& e) {
            crawlerRules.clear();
            leaveOut("the crawler rules", e);
        }
    }
    return Branding::RenderRobotsTxt(
        source.privatePaths, origin.empty() ? std::string() : origin + "/sitemap.xml",
        crawlerRules);
}

std::string GetSitemapXml(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper) {
    const std::string origin = SiteOrigin(webApp, endpointAuthHelper);
    std::vector<std::string> pages;
    const Branding::SiteIndexSource& source = Branding::RegisteredSiteIndex();
    if (source.pagesWithDates) {
        std::vector<Branding::SitemapPage> datedPages;
        if (!origin.empty()) {
            endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
                [&](Transaction& transaction) {
                    datedPages =
                        source.pagesWithDates(transaction, endpointAuthHelper.GetDatabaseHelper());
                });
        }
        return Branding::RenderDatedSitemapXml(origin, datedPages);
    }
    if (source.pages && !origin.empty()) {
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
            [&](Transaction& transaction) {
                pages = source.pages(transaction, endpointAuthHelper.GetDatabaseHelper());
            });
    }
    return Branding::RenderSitemapXml(origin, pages);
}

}  // namespace Endpoints
