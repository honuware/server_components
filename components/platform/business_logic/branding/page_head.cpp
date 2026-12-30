#include "business_logic/branding/page_head.h"

#include <algorithm>
#include <utility>

#include "util/logging.h"
#include "util/web_origin.h"

namespace Branding {

namespace {

PageTagsLookup& LookupSlot() {
    static PageTagsLookup lookup;
    return lookup;
}

bool& CanonicalLinksSlot() {
    static bool enabled = false;
    return enabled;
}

SiteHeadExtrasLookup& ExtrasSlot() {
    static SiteHeadExtrasLookup lookup;
    return lookup;
}

// Adds the origin of `address` to `origins`, unless it has none that may go in a
// security policy or is there already.
void AddOrigin(std::vector<std::string>& origins, std::string_view address) {
    // NormalizeHttpsOrigin reads "fonts/site.css" as a host; in a page it's a path.
    if (!address.starts_with("https://")) {
        return;
    }
    // It refuses a '*' anywhere in what it is given. One in the path or the query
    // says nothing about the site, so it is given the origin alone.
    const std::string origin = Util::NormalizeHttpsOrigin(OriginOf(address)).origin;
    if (!origin.empty() && std::find(origins.begin(), origins.end(), origin) == origins.end()) {
        origins.push_back(origin);
    }
}

void AddLine(std::string& html, std::string_view line) {
    html += "  ";
    html += line;
    html += "\n";
}

// Outside a string JSON has no `<`, so each one is inside a string, where
// \u003c means the same. Text already escaped comes back as it was.
std::string EscapeJsonForScript(std::string_view json) {
    std::string text;
    text.reserve(json.size());
    for (char c : json) {
        if (c == '<') {
            text += "\\u003c";
        } else {
            text += c;
        }
    }
    return text;
}

void AddMeta(std::string& html, std::string_view attribute, std::string_view name,
             std::string_view content) {
    if (content.empty()) {
        return;
    }
    AddLine(html, "<meta " + std::string(attribute) + "=\"" + std::string(name) +
                      "\" content=\"" + EscapeHtml(content) + "\">");
}

}  // namespace

bool HasControlCharacter(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto byte = static_cast<unsigned char>(text[i]);
        if (byte < 0x20 || byte == 0x7f) {
            return true;
        }
        // U+0080 to U+009F, which is C2 80 to C2 9F.
        if (byte == 0xc2 && i + 1 < text.size() &&
            static_cast<unsigned char>(text[i + 1]) < 0xa0) {
            return true;
        }
    }
    // U+2028 and U+2029, the line and paragraph separators.
    return text.find("\xe2\x80\xa8") != std::string_view::npos ||
           text.find("\xe2\x80\xa9") != std::string_view::npos;
}

std::size_t CountSiteHeadBlocks(std::string_view shell) {
    std::size_t count = 0;
    std::size_t from = 0;
    while (true) {
        std::size_t start = shell.find(kSiteHeadStart, from);
        if (start == std::string_view::npos) {
            break;
        }
        std::size_t end = shell.find(kSiteHeadEnd, start + kSiteHeadStart.size());
        if (end == std::string_view::npos) {
            break;
        }
        ++count;
        from = end + kSiteHeadEnd.size();
    }
    return count;
}

std::optional<std::string> FillSiteHead(std::string_view shell, std::string_view headHtml) {
    // Exactly one start and one end marker, in that order. Counting starts
    // alone would accept a stray second start marker inside the block.
    std::size_t start = shell.find(kSiteHeadStart);
    if (start == std::string_view::npos ||
        shell.find(kSiteHeadStart, start + 1) != std::string_view::npos) {
        return std::nullopt;
    }
    std::size_t end = shell.find(kSiteHeadEnd);
    if (end == std::string_view::npos || end < start ||
        shell.find(kSiteHeadEnd, end + 1) != std::string_view::npos) {
        return std::nullopt;
    }
    std::string filled;
    filled.reserve(shell.size() + headHtml.size());
    filled += shell.substr(0, start + kSiteHeadStart.size());
    filled += "\n";
    filled += headHtml;
    filled += "  ";
    filled += shell.substr(end);
    return filled;
}

std::string OriginOf(std::string_view url) {
    std::string origin;
    std::string_view rest = url;
    const std::size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) {
        origin = "https://";
    } else {
        origin = std::string(url.substr(0, scheme + 3));
        rest = url.substr(scheme + 3);
    }
    const std::size_t end = rest.find_first_of("/?#");
    const std::string_view host = rest.substr(0, end);
    if (host.empty()) {
        return std::string();
    }
    origin += host;
    if (HasControlCharacter(origin)) {
        return std::string();
    }
    return origin;
}

std::string AbsoluteUrl(std::string_view websiteUrl, std::string_view path) {
    if (path.empty()) {
        return std::string();
    }
    if (path.find("://") != std::string_view::npos) {
        return std::string(path);
    }
    std::string base(websiteUrl);
    if (base.empty()) {
        return std::string(path);
    }
    if (base.find("://") == std::string::npos) {
        base = "https://" + base;
    }
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    if (path.front() != '/') {
        base += "/";
    }
    return base + std::string(path);
}

std::string StructuredDataText(const Json::Value& structuredData) {
    if (structuredData.IsNull()) {
        return std::string();
    }
    return EscapeJsonForScript(structuredData.ToString());
}

bool IsMetaTagName(std::string_view name) {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '-' || c == '_' || c == ':';
    });
}

std::string RenderPageHead(const PageHead& head) {
    std::string html;
    AddLine(html, "<title>" + EscapeHtml(head.title) + "</title>");
    AddMeta(html, "name", "description", head.description);
    AddMeta(html, "name", "theme-color", head.themeColour);
    if (head.noIndex) {
        AddMeta(html, "name", "robots", "noindex");
    }
    if (!head.canonicalUrl.empty()) {
        AddLine(html, "<link rel=\"canonical\" href=\"" + EscapeHtml(head.canonicalUrl) + "\">");
    }
    for (const auto& [name, content] : head.metaTags) {
        if (!IsMetaTagName(name)) {
            // The name isn't quoted: it is whatever the app was given.
            LogWarning() << "page head: left out a meta tag whose name has a character "
                            "other than letters, digits, '.', '-', '_' and ':'\n";
            continue;
        }
        AddMeta(html, "name", name, content);
    }
    // The font links SiteConfigService would otherwise add after start-up. The
    // same addresses, so its own link is a cache hit (and it skips a link the
    // page already has).
    for (const FontPreconnect& preconnect : head.preconnects) {
        AddLine(html, "<link rel=\"preconnect\" href=\"" + EscapeHtml(preconnect.href) + "\"" +
                          (preconnect.crossorigin ? " crossorigin" : "") + ">");
    }
    for (const std::string& stylesheet : head.stylesheets) {
        AddLine(html, "<link rel=\"stylesheet\" href=\"" + EscapeHtml(stylesheet) + "\">");
    }
    // Link previews (Open Graph), which read only the served HTML.
    AddMeta(html, "property", "og:site_name", head.siteName);
    AddMeta(html, "property", "og:type", "website");
    AddMeta(html, "property", "og:title", head.title);
    AddMeta(html, "property", "og:description", head.description);
    AddMeta(html, "property", "og:url", head.pageUrl);
    AddMeta(html, "property", "og:image", head.imageUrl);
    if (!head.imageUrl.empty()) {
        AddMeta(html, "property", "og:image:alt", head.imageAlt);
        if (head.imageWidth > 0) {
            AddMeta(html, "property", "og:image:width", std::to_string(head.imageWidth));
        }
        if (head.imageHeight > 0) {
            AddMeta(html, "property", "og:image:height", std::to_string(head.imageHeight));
        }
    }
    AddMeta(html, "name", "twitter:card",
            head.imageUrl.empty() ? "summary" : "summary_large_image");
    if (!head.structuredData.empty()) {
        AddLine(html, "<script type=\"application/ld+json\" id=\"" +
                          std::string(kStructuredDataId) + "\">" +
                          EscapeJsonForScript(head.structuredData) +
                          "</script>");
    }
    return html;
}

PageSources PageSourcesOf(const PageHead& head) {
    PageSources sources;
    for (const std::string& stylesheet : head.stylesheets) {
        AddOrigin(sources.styles, stylesheet);
        AddOrigin(sources.fonts, stylesheet);
    }
    for (const FontPreconnect& preconnect : head.preconnects) {
        AddOrigin(sources.fonts, preconnect.href);
    }
    return sources;
}

Json::Value PageHeadToJson(const PageHead& head) {
    Json::JsonObject json{
        {"site_name", Json::Value(head.siteName)},
        {"title", Json::Value(head.title)},
        {"description", Json::Value(head.description)},
        {"image_url", Json::Value(head.imageUrl)},
        {"page_url", Json::Value(head.pageUrl)},
    };
    const auto addIfUsed = [&json](const char* name, const std::string& value) {
        if (!value.empty()) {
            json[name] = Json::Value(value);
        }
    };
    addIfUsed("canonical_url", head.canonicalUrl);
    addIfUsed("no_index", head.noIndex ? "true" : "");
    addIfUsed("not_found", head.notFound ? "true" : "");
    addIfUsed("structured_data", head.structuredData);
    if (!head.imageUrl.empty()) {
        addIfUsed("image_alt", head.imageAlt);
        addIfUsed("image_width", head.imageWidth > 0 ? std::to_string(head.imageWidth) : "");
        addIfUsed("image_height", head.imageHeight > 0 ? std::to_string(head.imageHeight) : "");
    }
    return Json::Value(std::move(json));
}

std::string FillSiteName(std::string_view text, std::string_view siteName) {
    if (text.find(kSiteNameToken) == std::string_view::npos) {
        return std::string(text);
    }
    if (siteName.empty()) {
        return std::string();
    }
    std::string filled;
    filled.reserve(text.size() + siteName.size());
    std::size_t from = 0;
    while (true) {
        const std::size_t at = text.find(kSiteNameToken, from);
        if (at == std::string_view::npos) {
            filled += text.substr(from);
            break;
        }
        filled += text.substr(from, at - from);
        filled += siteName;
        from = at + kSiteNameToken.size();
    }
    return filled;
}

void RegisterPageTagsLookup(PageTagsLookup lookup) {
    LookupSlot() = std::move(lookup);
}

const PageTagsLookup& RegisteredPageTagsLookup() {
    return LookupSlot();
}

void ClearPageTagsLookupForTest() {
    LookupSlot() = nullptr;
}

void RegisterCanonicalLinks(bool enabled) {
    CanonicalLinksSlot() = enabled;
}

bool CanonicalLinksRegistered() {
    return CanonicalLinksSlot();
}

void RegisterSiteHeadExtras(SiteHeadExtrasLookup lookup) {
    ExtrasSlot() = std::move(lookup);
}

const SiteHeadExtrasLookup& RegisteredSiteHeadExtras() {
    return ExtrasSlot();
}

}  // namespace Branding
