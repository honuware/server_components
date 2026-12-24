#include "get_page_head.h"

#include <exception>
#include <string>

#include "business_logic/tenancy/tenant_header.h"
#include "endpoint_auth_helper.h"
#include "page_route.h"
#include "web_app.h"
#include "business_logic/branding/page_head.h"
#include "business_logic/branding/site_settings_cache.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

// Longer than any real page address; a longer one is not a page.
constexpr std::size_t kMaxPathLength = 1024;

void HandleGet(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        Json::Value head = GetPageHead(*webApp, endpointAuthHelper, req, resp);
        if (resp.code == 200) {
            const std::string body = head.ToString();
            const std::string etag = Branding::MakeEtag(body);
            // Revalidated on every page change: a 304 when nothing moved.
            resp.set_header("Cache-Control", "no-cache");
            // Each site's answer is its own (control mode picks the site from
            // this header).
            resp.set_header("Vary", Tenancy::kSiteVary);
            resp.set_header("ETag", etag);
            if (Branding::IfNoneMatchMatches(req.get_header_value("If-None-Match"), etag)) {
                resp.code = 304;
            } else {
                resp.set_header("Content-Type", "application/json");
                resp.write(body);
            }
        }
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/page_head")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

Json::Value GetPageHead(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    const char* rawPath = req.url_params.get("path");
    const std::string asked = rawPath == nullptr ? std::string() : std::string(rawPath);
    if (asked.empty() || asked.front() != '/' || asked.size() > kMaxPathLength) {
        resp = ErrorResponse::ValidationError("path must be a page address, starting with /");
        return {};
    }
    const std::string path = PagePathFromUrl(asked);
    if (!IsPagePath(path)) {
        resp = ErrorResponse::ValidationError("path must be a page address, not /api/");
        return {};
    }
    Branding::PageHead head = LookUpPageHead(webApp, endpointAuthHelper, path);
    resp.code = 200;
    return Branding::PageHeadToJson(head);
}

}  // namespace Endpoints
