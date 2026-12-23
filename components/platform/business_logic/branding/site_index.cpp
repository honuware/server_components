#include "business_logic/branding/site_index.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <utility>

#include "business_logic/branding/page_head.h"
#include "util/logging.h"
#include "util/types.h"

namespace Branding {

namespace {

SiteIndexSource& SourceSlot() {
    static SiteIndexSource source;
    return source;
}

constexpr std::string_view kSitemapTemplate =
R"XML(<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
{urls}</urlset>
)XML";

constexpr std::string_view kSitemapUrlTemplate = "  <url><loc>{loc}</loc></url>\n";
constexpr std::string_view kSitemapDatedUrlTemplate =
    "  <url><loc>{loc}</loc><lastmod>{lastmod}</lastmod></url>\n";

// Fit to be the value of a robots.txt line: something, and all on that line.
bool IsRobotsValue(std::string_view value) {
    return value.find_first_not_of(' ') != std::string_view::npos &&
        !HasControlCharacter(value);
}

void AddDisallowLines(std::string& robots, const std::vector<std::string>& paths) {
    for (const std::string& path : paths) {
        robots += "Disallow: " + path + "\n";
    }
}

void AddCrawlerGroup(std::string& robots, const CrawlerRule& rule,
                     const std::vector<std::string>& privatePaths) {
    if (!IsRobotsValue(rule.userAgent)) {
        // Not quoted: it could put a line of its own in the log.
        LogWarning() << "robots.txt: dropped a crawler rule whose user agent is empty or "
                        "has a control character\n";
        return;
    }
    std::vector<std::string> paths;
    for (const std::string& path : rule.paths) {
        if (IsRobotsValue(path)) {
            paths.push_back(path);
        } else {
            LogWarning() << "robots.txt: dropped a path for " << rule.userAgent
                         << " that is empty or has a control character\n";
        }
    }
    if (paths.empty() && !rule.paths.empty()) {
        // With no path left the group would let the crawler in.
        return;
    }
    if (std::find(paths.begin(), paths.end(), "/") == paths.end()) {
        for (const std::string& path : privatePaths) {
            if (std::find(paths.begin(), paths.end(), path) == paths.end()) {
                paths.push_back(path);
            }
        }
    }
    robots += "\nUser-agent: " + rule.userAgent + "\n";
    if (paths.empty()) {
        robots += "Allow: /\n";
    }
    AddDisallowLines(robots, paths);
}

// "2026-12-23" in UTC, or empty for a year that isn't four digits.
std::string UtcDate(int64_t microseconds) {
    const auto day = std::chrono::floor<std::chrono::days>(
        std::chrono::sys_time<std::chrono::microseconds>(
            std::chrono::microseconds(microseconds)));
    const std::chrono::year_month_day date(day);
    const int year = static_cast<int>(date.year());
    if (year < 1000 || year > 9999) {
        return std::string();
    }
    char text[16];
    std::snprintf(text, sizeof(text), "%04d-%02u-%02u", year,
                  static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()));
    return text;
}

// One <url> per page: absolute on `origin`, each path once, those without a
// leading "/" skipped, at most `maxPages`.
std::string RenderSitemap(std::string_view origin, const std::vector<SitemapPage>& pages,
                          std::size_t maxPages) {
    std::string urls;
    if (!origin.empty()) {
        std::set<std::string> seen;
        for (const SitemapPage& page : pages) {
            if (page.path.empty() || page.path.front() != '/' || seen.contains(page.path)) {
                continue;
            }
            if (seen.size() == maxPages) {
                LogWarning() << "sitemap.xml: more than " << maxPages
                             << " pages; the rest are left out\n";
                break;
            }
            seen.insert(page.path);
            KeyValueTable params;
            // The same escaping as the page's head: & < > " ' are XML's five too.
            params["loc"] = EscapeHtml(AbsoluteUrl(origin, page.path));
            const std::string lastModified =
                page.lastModifiedUs ? UtcDate(*page.lastModifiedUs) : std::string();
            if (lastModified.empty()) {
                urls += FormatString(kSitemapUrlTemplate, params);
            } else {
                params["lastmod"] = lastModified;
                urls += FormatString(kSitemapDatedUrlTemplate, params);
            }
        }
    }
    KeyValueTable params;
    params["urls"] = urls;
    return FormatString(kSitemapTemplate, params);
}

}  // namespace

void RegisterSiteIndex(SiteIndexSource source) {
    SourceSlot() = std::move(source);
}

const SiteIndexSource& RegisteredSiteIndex() {
    return SourceSlot();
}

void ClearSiteIndexForTest() {
    SourceSlot() = SiteIndexSource{};
}

std::string RenderRobotsTxt(
    const std::vector<std::string>& privatePaths, std::string_view sitemapUrl,
    const std::vector<CrawlerRule>& crawlerRules) {
    std::string robots = "User-agent: *\n";
    if (privatePaths.empty()) {
        robots += "Allow: /\n";
    }
    AddDisallowLines(robots, privatePaths);
    for (const CrawlerRule& rule : crawlerRules) {
        AddCrawlerGroup(robots, rule, privatePaths);
    }
    if (IsRobotsValue(sitemapUrl)) {
        robots += "\nSitemap: " + std::string(sitemapUrl) + "\n";
    } else if (!sitemapUrl.empty()) {
        LogWarning() << "robots.txt: left out the sitemap, whose address is blank or has a "
                        "control character\n";
    }
    return robots;
}

std::string RenderSitemapXml(std::string_view origin, const std::vector<std::string>& paths) {
    std::vector<SitemapPage> pages;
    pages.reserve(paths.size());
    for (const std::string& path : paths) {
        pages.push_back(SitemapPage{path, std::nullopt});
    }
    // Never cut: an app that gives no dates gets the list it always did.
    return RenderSitemap(origin, pages, pages.size());
}

std::string RenderDatedSitemapXml(
    std::string_view origin, const std::vector<SitemapPage>& pages) {
    return RenderSitemap(origin, pages, kMaxSitemapPages);
}

}  // namespace Branding
