#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/branding/page_sources.h"
#include "business_logic/branding/site_font_inventory.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/html_escape.h"
#include "util/json_value.h"

namespace Branding {

// Beta feedback 9.4 — the server fills in the page head.
//
// The UI build's index.html carries ONE marked block in its <head>:
//
//     <!-- site-head -->
//     ...the build's defaults...
//     <!-- /site-head -->
//
// The server keeps a copy of that file (PageShellSource) and, for each page
// address, replaces what lies between the markers with the site's own tags:
// its font links, title, description, theme colour and link-preview tags. The
// fonts are then in the first byte of the page, instead of arriving after the
// app has started.
inline constexpr std::string_view kSiteHeadStart = "<!-- site-head -->";
inline constexpr std::string_view kSiteHeadEnd = "<!-- /site-head -->";

// Every value the server puts in the page goes through this: a class name is
// studio data, and studio data must never become markup. It is foundation's
// EscapeHtml (util/html_escape.h), under the name the page's callers use.
using ::EscapeHtml;

// Whether `text` (UTF-8) has a control character, or one of Unicode's two line
// separators, which some readers also end a line at.
bool HasControlCharacter(std::string_view text);

// How many complete marked blocks `shell` holds. A usable shell has exactly one.
std::size_t CountSiteHeadBlocks(std::string_view shell);

// `shell` with the block's contents replaced by `headHtml` (the markers stay,
// so the result can be filled again). nullopt unless there is exactly one block.
std::optional<std::string> FillSiteHead(std::string_view shell, std::string_view headHtml);

// `path` made absolute against the site's address, for the link-preview tags,
// which must be absolute. An empty path stays empty; a path that already has a
// scheme is returned as it is; a site address with no scheme gets https://.
std::string AbsoluteUrl(std::string_view websiteUrl, std::string_view path);

// The scheme and host of an address, without its path, query or fragment:
// "https://studio.test/login" -> "https://studio.test". site_info's
// website_url is the site's sign-in page, so the page route takes its origin.
// An address with no scheme gets https://; no host at all gives "", and so does
// one with a control character in it: the origin goes in the page, the sitemap
// and robots.txt, where a line break would start a line of its own. A space
// can't, and stays.
std::string OriginOf(std::string_view url);

// Everything one page's head says.
struct PageHead {
    std::string siteName;
    std::string title;
    std::string description;
    std::string themeColour;
    std::string imageUrl;   // absolute, or empty for none
    std::string pageUrl;    // absolute, or empty for none
    std::vector<FontPreconnect> preconnects;
    std::vector<std::string> stylesheets;

    // Everything below is off until an app asks for it (PageTags,
    // RegisterCanonicalLinks, RegisterSiteHeadExtras).
    std::string canonicalUrl;    // absolute, or empty for no canonical link
    bool noIndex = false;        // "robots: noindex"
    bool notFound = false;       // the page route answers 404
    std::string structuredData;  // StructuredDataText's answer, or empty for none
    std::string imageAlt;        // these three describe imageUrl
    int imageWidth = 0;          // 0 for not known
    int imageHeight = 0;
    std::vector<std::pair<std::string, std::string>> metaTags;  // name, content
};

// The id of the one structured-data block in a page.
inline constexpr std::string_view kStructuredDataId = "page-json-ld";

// Structured data as it goes in the page and in GET /api/page_head: JSON, with
// every `<` written as \u003c. That is the same JSON, and no value in it can
// then end the script block it sits in. Empty for a null value.
std::string StructuredDataText(const Json::Value& structuredData);

// A <meta> name an app may add: letters, digits and . - _ : only, not empty.
bool IsMetaTagName(std::string_view name);

// The tags, one per line, every value escaped. Empty values leave their tags
// out, as does a metaTags entry whose name IsMetaTagName refuses (it is logged).
std::string RenderPageHead(const PageHead& head);

// Where the page's font links lead, for its security policy. A stylesheet's
// origin is in both lists, as a font may be kept beside it; a preconnect's is in
// `fonts` alone. An address that has no plain https origin (http, a wildcard in
// the host, an IP address) is left out, and so is one with no scheme.
PageSources PageSourcesOf(const PageHead& head);

// Beta feedback 13.1 — what GET /api/page_head answers: the page's own fields,
// for the browser to set as it moves between pages. Every value a string (a
// title that reads "2026" stays one). The font links and theme colour aren't
// in it; the app applies those from site_info.
//
// The fields an app has to ask for are there only when the page uses them, and
// are strings too: `canonical_url`, `no_index` and `not_found` ("true"),
// `structured_data` (JSON text), `image_alt`, `image_width`, `image_height`.
// A browser moving to a page without one takes the last page's tag away.
Json::Value PageHeadToJson(const PageHead& head);

// ---- per-page tags: the app's hook -------------------------------------------

// What the app knows about one page address: a class, an instructor, an event,
// or one of its fixed pages ("Classes", "Events"). Empty fields fall back to the
// site's own. A title or description may name the site as `{site_name}`
// (Beta feedback 13.1): the studio's name is data, the sentence the app's.
//
// Everything after imageUrl is optional, and leaving it alone gives the page
// exactly the head it had without it. An event page, say:
//
//     Branding::PageTags tags;
//     tags.title = event.name;
//     tags.imageUrl = "/api/public_photo/events/12";
//     tags.imageAlt = event.photoDescription;
//     tags.structuredData = Json::Value(Json::JsonObject{
//         {"@context", Json::Value("https://schema.org")},
//         {"@type", Json::Value("Event")},
//         {"name", Json::Value(event.name)}});
//     tags.noIndex = event.isOver;
//
// and an address that looks like an event's but names none:
//
//     Branding::PageTags tags;
//     tags.title = "Event not found";
//     tags.notFound = true;
//     tags.suppressDefaults = true;
struct PageTags {
    std::string title;
    std::string description;
    std::string imageUrl;   // a path on this site (or absolute)
    // Keeps the page out of search. It then has no canonical link either.
    bool noIndex = false;
    // The address names nothing. The page is still served, so the app can say
    // so in its own words, but as a 404 that is never cached, and noIndex.
    bool notFound = false;
    // schema.org data for search engines, as one JSON object or array.
    Json::Value structuredData;
    // What imageUrl shows, and its size in pixels. Ignored without an imageUrl:
    // they would describe the site's logo.
    std::string imageAlt;
    int imageWidth = 0;
    int imageHeight = 0;
    // No site description and no logo picture for this page: an empty
    // description or imageUrl then means none, not the site's own.
    bool suppressDefaults = false;
};

// The token a page's title or description names the site by.
inline constexpr std::string_view kSiteNameToken = "{site_name}";

// `text` with every `{site_name}` replaced by `siteName`. A text that names the
// site when the site has no name says nothing, so it comes back empty and the
// site's own value is used instead.
std::string FillSiteName(std::string_view text, std::string_view siteName);

// Looks up the tags for `path` (no query string, `/` for the home page), or
// nullopt when the address isn't one of the app's pages. Runs inside a
// transaction; keep it to a query or two, since it is on the path of every
// first visit to a page (the answer is then cached for a minute).
using PageTagsLookup =
    std::function<std::optional<PageTags>(Transaction&, DatabaseHelper, std::string_view path)>;

// Process-global, as RegisterSiteInfoBlock is. A second registration replaces
// the first; an empty function removes it.
void RegisterPageTagsLookup(PageTagsLookup lookup);
const PageTagsLookup& RegisteredPageTagsLookup();
void ClearPageTagsLookupForTest();

// ---- canonical links ----------------------------------------------------------

// Gives every page `<link rel="canonical">`: the site's address and the page's
// path, with no query, so a search engine counts /events?utm=x as /events. A
// noIndex page has none, nor does a site with no address. Off until an app
// calls this at start-up:
//
//     Branding::RegisterCanonicalLinks();
void RegisterCanonicalLinks(bool enabled = true);
bool CanonicalLinksRegistered();

// ---- tags for every page ------------------------------------------------------

// What a site adds to the head of all its pages.
struct SiteHeadExtras {
    // <meta name="..." content="...">, in order: a search engine's verification
    // code, say. An empty content leaves its tag out.
    std::vector<std::pair<std::string, std::string>> metaTags;
    // Keeps the whole site out of search (a site that isn't open yet).
    bool noIndex = false;
};

// Runs inside a transaction on the path of every page, as PageTagsLookup does,
// so keep it to a query:
//
//     Branding::RegisterSiteHeadExtras([](Transaction& transaction, DatabaseHelper) {
//         Branding::SiteHeadExtras extras;
//         extras.metaTags.emplace_back("google-site-verification", ReadCode(transaction));
//         return extras;
//     });
//
// A second registration replaces the first; an empty function removes it.
using SiteHeadExtrasLookup = std::function<SiteHeadExtras(Transaction&, DatabaseHelper)>;
void RegisterSiteHeadExtras(SiteHeadExtrasLookup lookup);
const SiteHeadExtrasLookup& RegisteredSiteHeadExtras();

}  // namespace Branding
