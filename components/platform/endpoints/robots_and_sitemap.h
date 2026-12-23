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
//
// robots.txt answers with the private paths whatever fails behind it: a crawler
// that gets no robots.txt takes it that everything is open. If the crawler
// rules or the site's address couldn't be read, they are left out, `complete`
// (when given) is set to false, and the route sends `no-store` so the next
// crawler asks again.
std::string GetRobotsTxt(
    WebApp& webApp, EndpointAuthHelper& endpointAuthHelper, bool* complete = nullptr);
std::string GetSitemapXml(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper);

}  // namespace Endpoints
