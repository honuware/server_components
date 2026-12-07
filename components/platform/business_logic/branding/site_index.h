#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Branding {

// Beta feedback 13.1 — what a search engine is told about a site:
// `/robots.txt` and `/sitemap.xml`.
//
// The framework serves both; the app says what goes in them, since the page
// addresses are the app's (its UI's routes, its classes and instructors).
struct SiteIndexSource {
    // Every page address a search engine should know about, as paths ("/",
    // "/classes/12"). Runs inside a transaction.
    std::function<std::vector<std::string>(Transaction&, DatabaseHelper)> pages;
    // Address prefixes crawlers should leave alone: the signed-in areas
    // ("/my/", "/manage"). Never "/api/": a search engine that runs the page
    // fetches its data from there, and link previews fetch its photos.
    std::vector<std::string> privatePaths;
};

// Process-global, as RegisterPageTagsLookup is. A second registration replaces
// the first.
void RegisterSiteIndex(SiteIndexSource source);
const SiteIndexSource& RegisteredSiteIndex();
void ClearSiteIndexForTest();

// robots.txt: every crawler, kept out of `privatePaths`, pointed at the
// sitemap when its address is known (an empty `sitemapUrl` leaves the line out).
std::string RenderRobotsTxt(
    const std::vector<std::string>& privatePaths, std::string_view sitemapUrl);

// sitemap.xml: one <url> per path, made absolute on `origin`
// ("https://studio.test"), in the order given, each once. A sitemap's
// addresses must be absolute, so with no origin the list is empty. A path that
// doesn't start with "/" is skipped.
std::string RenderSitemapXml(std::string_view origin, const std::vector<std::string>& paths);

}  // namespace Branding
