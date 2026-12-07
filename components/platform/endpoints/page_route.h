#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "business_logic/branding/page_head.h"
#include "business_logic/branding/page_shell_source.h"
#include "business_logic/branding/site_settings_cache.h"
#include "util/json_value.h"

class WebApp;
class EndpointAuthHelper;  // global, like WebApp

namespace Endpoints {

// Beta feedback 9.4 — the page route.
//
// Every GET for an address outside /api/ that no other route answers comes
// here (Crow's catch-all), once WebApp has a PageShellSource. It answers with
// the UI build's index.html, its `site-head` block filled in for this site and
// this address. /api/ addresses never do: an unknown one keeps Crow's 404.

// The address a page is cached and looked up under: the path without its query
// string, with CloudFront's default root object (`/index.html`) read as `/`.
std::string PagePathFromUrl(std::string_view url);

// True for an address the page route serves: not /api or anything under it.
bool IsPagePath(std::string_view path);

// The head for `path`, from the site's settings (site_info's JSON) and, when
// the app's hook knows the address, the page's own tags.
Branding::PageHead BuildPageHead(
    const Json::Value& siteInfo,
    std::string_view path,
    const std::optional<Branding::PageTags>& pageTags);

// The head for `path` on the request's site, uncached: the site's settings
// (site_info's cached answer) plus the app's tags for the address. The page
// route and GET /api/page_head both build it here, so the served page and the
// browser's tab always say the same (Beta feedback 13.1).
Branding::PageHead LookUpPageHead(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    std::string_view path);

// The filled-in page for `path`, from the cache when it holds a current copy
// (keyed by site, address and the shell's own tag, so a UI deploy is seen at
// once). Cleared by the same writes as site_info's.
Branding::CachedAnswer GetCachedPage(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const Branding::PageShell& shell,
    std::string_view path);

}  // namespace Endpoints
