#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
// An address with no scheme gets https://; no host at all gives "".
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
};

// The tags, one per line, every value escaped. Empty values leave their tags out.
std::string RenderPageHead(const PageHead& head);

// Beta feedback 13.1 — what GET /api/page_head answers: the page's own fields,
// for the browser to set as it moves between pages. Every value a string (a
// title that reads "2026" stays one). The font links and theme colour aren't
// in it; the app applies those from site_info.
Json::Value PageHeadToJson(const PageHead& head);

// ---- per-page tags: the app's hook -------------------------------------------

// What the app knows about one page address: a class, an instructor, an event,
// or one of its fixed pages ("Classes", "Events"). Empty fields fall back to the
// site's own. A title or description may name the site as `{site_name}`
// (Beta feedback 13.1): the studio's name is data, the sentence the app's.
struct PageTags {
    std::string title;
    std::string description;
    std::string imageUrl;   // a path on this site (or absolute)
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

}  // namespace Branding
