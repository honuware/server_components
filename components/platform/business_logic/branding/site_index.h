#pragma once

#include <cstdint>
#include <functional>
#include <optional>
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
//
//     Branding::SiteIndexSource source;
//     source.privatePaths = {"/my/", "/manage"};
//     source.pagesWithDates = &EventPages;    // path and when it last changed
//     source.crawlerRules = [](Transaction& transaction, DatabaseHelper) {
//         return std::vector<Branding::CrawlerRule>{{"GPTBot", {"/"}}};
//     };
//     Branding::RegisterSiteIndex(source);

// What one crawler may not open, on top of the private paths.
struct CrawlerRule {
    std::string userAgent;           // "GPTBot"
    std::vector<std::string> paths;  // address prefixes; "/" for the whole site
};

// One page of the sitemap.
struct SitemapPage {
    std::string path;
    // When the page last changed, in microseconds since 1970 (UTC), if known.
    std::optional<int64_t> lastModifiedUs;
};

struct SiteIndexSource {
    // Every page address a search engine should know about, as paths ("/",
    // "/classes/12"). Runs inside a transaction.
    std::function<std::vector<std::string>(Transaction&, DatabaseHelper)> pages;
    // Address prefixes crawlers should leave alone: the signed-in areas
    // ("/my/", "/manage"). Never "/api/": a search engine that runs the page
    // fetches its data from there, and link previews fetch its photos.
    std::vector<std::string> privatePaths;
    // Optional: rules for single crawlers. Runs inside a transaction. If it
    // throws, robots.txt is served without them, private paths and all.
    std::function<std::vector<CrawlerRule>(Transaction&, DatabaseHelper)> crawlerRules;
    // Optional: `pages` with the time each last changed. Used instead of
    // `pages` when it is set. Runs inside a transaction.
    std::function<std::vector<SitemapPage>(Transaction&, DatabaseHelper)> pagesWithDates;
};

// Process-global, as RegisterPageTagsLookup is. A second registration replaces
// the first.
void RegisterSiteIndex(SiteIndexSource source);
const SiteIndexSource& RegisteredSiteIndex();
void ClearSiteIndexForTest();

// robots.txt: every crawler, kept out of `privatePaths`, pointed at the
// sitemap when its address is known (an empty `sitemapUrl` leaves the line out,
// as does one with a line break or other control character, which is logged).
//
// Each crawler rule is a group of its own after the group for everyone. A
// crawler with its own group reads only that one, so the private paths are
// repeated in it: naming a crawler never opens an area to it. A user agent or
// path that is empty or has a line break or other control character is dropped
// and logged; a rule left with none of its paths that way is dropped too.
std::string RenderRobotsTxt(
    const std::vector<std::string>& privatePaths, std::string_view sitemapUrl,
    const std::vector<CrawlerRule>& crawlerRules = {});

// sitemap.xml: one <url> per path, made absolute on `origin`
// ("https://studio.test"), in the order given, each once. A sitemap's
// addresses must be absolute, so with no origin the list is empty. A path that
// doesn't start with "/" is skipped.
std::string RenderSitemapXml(std::string_view origin, const std::vector<std::string>& paths);

// The most addresses one sitemap may hold (sitemaps.org).
inline constexpr std::size_t kMaxSitemapPages = 50000;

// As above, with each page's time as <lastmod>, a UTC date ("2026-12-23"). A
// list over kMaxSitemapPages is cut there and logged.
std::string RenderDatedSitemapXml(
    std::string_view origin, const std::vector<SitemapPage>& pages);

}  // namespace Branding
