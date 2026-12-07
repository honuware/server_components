#include "business_logic/branding/site_index.h"

#include <set>
#include <utility>

#include "business_logic/branding/page_head.h"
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
    const std::vector<std::string>& privatePaths, std::string_view sitemapUrl) {
    std::string robots = "User-agent: *\n";
    if (privatePaths.empty()) {
        robots += "Allow: /\n";
    }
    for (const std::string& path : privatePaths) {
        robots += "Disallow: " + path + "\n";
    }
    if (!sitemapUrl.empty()) {
        robots += "\nSitemap: " + std::string(sitemapUrl) + "\n";
    }
    return robots;
}

std::string RenderSitemapXml(std::string_view origin, const std::vector<std::string>& paths) {
    std::string urls;
    if (!origin.empty()) {
        std::set<std::string> seen;
        for (const std::string& path : paths) {
            if (path.empty() || path.front() != '/' || !seen.insert(path).second) {
                continue;
            }
            KeyValueTable params;
            // The same escaping as the page's head: & < > " ' are XML's five too.
            params["loc"] = EscapeHtml(AbsoluteUrl(origin, path));
            urls += FormatString(kSitemapUrlTemplate, params);
        }
    }
    KeyValueTable params;
    params["urls"] = urls;
    return FormatString(kSitemapTemplate, params);
}

}  // namespace Branding
