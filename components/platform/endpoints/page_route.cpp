#include "page_route.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "business_logic/tenancy/tenant_header.h"
#include "endpoint_auth_helper.h"
#include "request_site.h"
#include "site_info.h"
#include "web_app.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/site_settings_generation.h"

namespace Endpoints {

namespace {

// Each studio's page is its own: a site key picks the tenant, so a shared cache
// must keep one copy per key.
constexpr const char* kPageCacheControl = "public, s-maxage=60, stale-if-error=86400";

std::string StringAt(const Json::Value& object, std::string_view key) {
    const Json::Value* child = nullptr;
    if (object.HasChild(key, &child) && child->Is<std::string>()) {
        return child->Get<std::string>();
    }
    return std::string();
}

const Json::Value* ChildAt(const Json::Value& object, std::string_view key) {
    const Json::Value* child = nullptr;
    return object.HasChild(key, &child) ? child : nullptr;
}

// A site has one address for each page (search engines, and sign-in cookies, which
// belong to one domain): a page asked for at another of its domains is sent to the
// primary. Only where the visitor's address found the site; a distribution that
// names its site by key keeps whatever address it answers at.
bool RedirectToPrimaryDomain(
    WebApp& webApp, const crow::request& req, crow::response& resp, const std::string& path) {
    // Files about the address they're at, for an app that has no route for them.
    if (path == "/robots.txt" || path == "/sitemap.xml") {
        return false;
    }
    const RequestSite site = RequestSiteFor(webApp, req);
    if (site.outcome != RequestSite::Outcome::Found || !site.byHost ||
        site.primaryDomain.empty() || site.primaryDomain == site.domain) {
        return false;
    }
    // raw_url has the query. The host is ours, so whatever the visitor put in the
    // path stays a path.
    const std::string& asked = req.raw_url.empty() ? req.url : req.raw_url;
    const bool usable = !asked.empty() && asked.front() == '/' &&
        std::none_of(asked.begin(), asked.end(),
            [](unsigned char c) { return c <= 0x20 || c == 0x7f; });
    resp.code = 301;
    resp.set_header("Location",
        "https://" + site.primaryDomain + (usable ? asked : std::string("/")));
    // Without a limit a browser keeps a 301 for good, and would go on leaving an
    // address that has since become the primary.
    resp.set_header("Cache-Control", "public, max-age=60");
    resp.set_header("Vary", Tenancy::kSiteVary);
    return true;
}

void HandlePage(WebApp* webApp, const crow::request& req, crow::response& resp) {
    // Crow has already set 404 (no route) or 405 (a route, but for another
    // method). Only an unanswered GET for a page address goes further.
    if (resp.code != 404 || req.method != crow::HTTPMethod::Get) {
        return;
    }
    const std::string path = PagePathFromUrl(req.url);
    if (!IsPagePath(path)) {
        return;
    }
    if (RedirectToPrimaryDomain(*webApp, req, resp, path)) {
        return;
    }
    Branding::PageShellSourcePtr source = webApp->GetPageShellSource();
    if (!source) {
        return;
    }
    try {
        std::optional<Branding::PageShell> shell = source->Current();
        if (!shell.has_value()) {
            // Before the first fetch has succeeded. An error status, so
            // CloudFront serves its last good copy (stale-if-error) instead.
            resp.code = 503;
            resp.set_header("Cache-Control", "no-store");
            resp.set_header("Retry-After", "10");
            resp.set_header("Content-Type", "text/plain; charset=utf-8");
            resp.write("The site is starting. Please try again in a moment.");
            return;
        }

        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        const ServedPage served =
            GetCachedPage(*webApp, endpointAuthHelper, *shell, path);
        const Branding::CachedAnswer& page = served.answer;
        // For the policy SecurityHeaders sends with it. A 304 is sent with one too,
        // and the browser uses that one from then on.
        if (req.middleware_context != nullptr) {
            webApp->GetApp().get_context<SecurityHeaders>(req).pageSources = page.sources;
        }

        if (served.notFound) {
            // No ETag, and If-None-Match isn't read: a 304 would say the page
            // is there.
            resp.code = 404;
            resp.set_header("Cache-Control", "no-store");
            resp.set_header("Vary", Tenancy::kSiteVary);
            resp.set_header("Content-Type", "text/html; charset=utf-8");
            resp.write(page.body);
            return;
        }

        resp.set_header("Cache-Control", kPageCacheControl);
        resp.set_header("Vary", Tenancy::kSiteVary);
        resp.set_header("ETag", page.etag);
        if (Branding::IfNoneMatchMatches(req.get_header_value("If-None-Match"), page.etag)) {
            resp.code = 304;
        } else {
            resp.code = 200;
            resp.set_header("Content-Type", "text/html; charset=utf-8");
            resp.write(page.body);
        }
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_CATCHALL_ROUTE(webApp->GetApp())(
            [=](const crow::request& req, crow::response& resp) {
                HandlePage(webApp, req, resp);
            });
    }
} g_setupRouting;

}  // namespace

std::string PagePathFromUrl(std::string_view url) {
    std::string path(url.substr(0, url.find_first_of("?#")));
    if (path.empty() || path == "/index.html") {
        return "/";
    }
    return path;
}

bool IsPagePath(std::string_view path) {
    return !(path == "/api" || path.rfind("/api/", 0) == 0);
}

Branding::PageHead BuildPageHead(
    const Json::Value& siteInfo,
    std::string_view path,
    const std::optional<Branding::PageTags>& pageTags,
    const Branding::SiteHeadExtras& extras,
    bool canonicalLinks) {
    Branding::PageHead head;
    // website_url is the sign-in page's address; the site is its origin.
    const std::string websiteUrl = Branding::OriginOf(StringAt(siteInfo, "website_url"));
    head.siteName = StringAt(siteInfo, "display_name");

    std::string siteTitle;
    std::string siteDescription;
    if (const Json::Value* content = ChildAt(siteInfo, "content")) {
        siteTitle = StringAt(*content, Secrets::kSiteBrowserTitle);
        // The line under the home page's headline: the studio's own one-line
        // description of itself.
        siteDescription = StringAt(*content, Secrets::kSiteHeroSubline);
    }
    if (siteTitle.empty()) {
        siteTitle = head.siteName;
    }
    if (const Json::Value* theme = ChildAt(siteInfo, "theme")) {
        head.themeColour = StringAt(*theme, "--theme-primary");
    }

    head.title = siteTitle;
    if (!pageTags.has_value() || !pageTags->suppressDefaults) {
        head.description = siteDescription;
        head.imageUrl = Branding::AbsoluteUrl(websiteUrl, StringAt(siteInfo, "logo_url"));
    }
    if (pageTags.has_value()) {
        // Beta feedback 13.1: the app's fixed pages name the studio as
        // {site_name}; with no name, the site's own title and description stand.
        const std::string pageTitle = Branding::FillSiteName(pageTags->title, head.siteName);
        const std::string pageDescription =
            Branding::FillSiteName(pageTags->description, head.siteName);
        if (!pageTitle.empty()) {
            head.title = siteTitle.empty() ? pageTitle : pageTitle + " | " + siteTitle;
        }
        if (!pageDescription.empty()) {
            head.description = pageDescription;
        }
        if (!pageTags->imageUrl.empty()) {
            head.imageUrl = Branding::AbsoluteUrl(websiteUrl, pageTags->imageUrl);
            head.imageAlt = pageTags->imageAlt;
            head.imageWidth = pageTags->imageWidth;
            head.imageHeight = pageTags->imageHeight;
        }
        head.notFound = pageTags->notFound;
        head.noIndex = pageTags->noIndex || pageTags->notFound;
        head.structuredData = Branding::StructuredDataText(pageTags->structuredData);
    }
    head.noIndex = head.noIndex || extras.noIndex;
    head.metaTags = extras.metaTags;
    head.pageUrl = websiteUrl.empty() ? std::string() : Branding::AbsoluteUrl(websiteUrl, path);
    if (canonicalLinks && !head.noIndex && !websiteUrl.empty()) {
        // Joined here, not by AbsoluteUrl: that takes a path holding "://" for
        // a whole address, and the path is whatever the visitor asked for.
        const std::string pagePath = PagePathFromUrl(path);
        head.canonicalUrl = websiteUrl + (pagePath.front() == '/' ? "" : "/") + pagePath;
    }

    if (const Json::Value* fonts = ChildAt(siteInfo, "fonts")) {
        if (const Json::Value* preconnects = ChildAt(*fonts, "preconnects")) {
            if (const Json::JsonArray* list = preconnects->TryGetArray()) {
                for (const Json::Value& item : *list) {
                    Branding::FontPreconnect preconnect;
                    preconnect.href = StringAt(item, "href");
                    const Json::Value* crossorigin = ChildAt(item, "crossorigin");
                    preconnect.crossorigin =
                        crossorigin != nullptr && crossorigin->Is<bool>() && crossorigin->Get<bool>();
                    if (!preconnect.href.empty()) {
                        head.preconnects.push_back(preconnect);
                    }
                }
            }
        }
        if (const Json::Value* stylesheets = ChildAt(*fonts, "stylesheets")) {
            if (const Json::JsonArray* list = stylesheets->TryGetArray()) {
                for (const Json::Value& item : *list) {
                    if (item.Is<std::string>() && !item.Get<std::string>().empty()) {
                        head.stylesheets.push_back(item.Get<std::string>());
                    }
                }
            }
        }
    }
    return head;
}

Branding::PageHead LookUpPageHead(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    std::string_view path) {
    Branding::CachedAnswer siteInfo =
        GetCachedSiteInfo(webApp, endpointAuthHelper, /*fresh=*/false);
    std::optional<Branding::PageTags> pageTags;
    Branding::SiteHeadExtras extras;
    const Branding::PageTagsLookup& lookup = Branding::RegisteredPageTagsLookup();
    const Branding::SiteHeadExtrasLookup& extrasLookup = Branding::RegisteredSiteHeadExtras();
    if (lookup || extrasLookup) {
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
            [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = endpointAuthHelper.GetDatabaseHelper();
                if (lookup) {
                    pageTags = lookup(transaction, databaseHelper, path);
                }
                if (extrasLookup) {
                    extras = extrasLookup(transaction, databaseHelper);
                }
            });
    }
    return BuildPageHead(Json::Value::FromText(siteInfo.body), path, pageTags, extras,
                         Branding::CanonicalLinksRegistered());
}

ServedPage GetCachedPage(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const Branding::PageShell& shell,
    std::string_view path) {
    const Tenancy::TenantContext& tenant = endpointAuthHelper.GetTenantContext();
    // The shell's own tag is part of the key: a UI deploy changes the script
    // names, and a page that named the old ones must not outlive it.
    const std::string key = "page|" + tenant.siteKey + "|" + tenant.databaseName + "|" +
        Branding::MakeEtag(shell.html) + "|" + std::string(path);
    Branding::SiteSettingsCache& cache = webApp.GetSiteSettingsCache();
    if (std::optional<Branding::CachedAnswer> kept = cache.Find(key)) {
        return ServedPage{*kept, false};
    }
    // Read BEFORE building, as site_info does.
    const std::uint64_t generation = Secrets::SiteSettingsGeneration();

    Branding::PageHead head = LookUpPageHead(webApp, endpointAuthHelper, path);
    std::optional<std::string> filled =
        Branding::FillSiteHead(shell.html, Branding::RenderPageHead(head));
    if (!filled.has_value()) {
        // PageShellSource only keeps a shell with one block, so this is a bug.
        throw std::runtime_error("the page shell has no single site-head block");
    }
    ServedPage page;
    page.notFound = head.notFound;
    page.answer.body = std::move(*filled);
    page.answer.etag = Branding::MakeEtag(page.answer.body);
    page.answer.sources = Branding::PageSourcesOf(head);
    if (!page.notFound) {
        cache.Store(key, generation, page.answer);
    }
    return page;
}

}  // namespace Endpoints
