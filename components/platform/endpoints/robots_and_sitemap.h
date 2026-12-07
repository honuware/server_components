#pragma once

#include <string>

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// Beta feedback 13.1 — `GET /robots.txt` and `GET /sitemap.xml`, for the
// request's site, from what the app registered (Branding::RegisterSiteIndex).
//
// Outside /api/ because that's where crawlers look; Crow's explicit routes win
// over the page route's catch-all. Public, and they read no session. Both are
// kept an hour by CloudFront and the browser. With nothing registered, robots
// allows everything and the sitemap is an empty list.
//
// The site's address is the origin of site_info's website_url, as the page
// route's og:url is.
std::string GetRobotsTxt(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper);
std::string GetSitemapXml(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper);

}  // namespace Endpoints
