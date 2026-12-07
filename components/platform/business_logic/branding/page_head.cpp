#include "business_logic/branding/page_head.h"

#include <utility>

namespace Branding {

namespace {

PageTagsLookup& LookupSlot() {
    static PageTagsLookup lookup;
    return lookup;
}

void AddLine(std::string& html, std::string_view line) {
    html += "  ";
    html += line;
    html += "\n";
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

std::string EscapeHtml(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': escaped += "&amp;"; break;
            case '<': escaped += "&lt;"; break;
            case '>': escaped += "&gt;"; break;
            case '"': escaped += "&quot;"; break;
            case '\'': escaped += "&#39;"; break;
            default: escaped += c; break;
        }
    }
    return escaped;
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
    return origin + std::string(host);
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

std::string RenderPageHead(const PageHead& head) {
    std::string html;
    AddLine(html, "<title>" + EscapeHtml(head.title) + "</title>");
    AddMeta(html, "name", "description", head.description);
    AddMeta(html, "name", "theme-color", head.themeColour);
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
    AddMeta(html, "name", "twitter:card",
            head.imageUrl.empty() ? "summary" : "summary_large_image");
    return html;
}

Json::Value PageHeadToJson(const PageHead& head) {
    return Json::Value(Json::JsonObject{
        {"site_name", Json::Value(head.siteName)},
        {"title", Json::Value(head.title)},
        {"description", Json::Value(head.description)},
        {"image_url", Json::Value(head.imageUrl)},
        {"page_url", Json::Value(head.pageUrl)},
    });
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

}  // namespace Branding
