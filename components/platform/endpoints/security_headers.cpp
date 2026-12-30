#include "security_headers.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/auth/server_config.h"
#include "util/web_origin.h"

namespace Endpoints {
namespace {

// Header values are constants so the production overhead is one
// pointer copy per response, no string formatting.

// One year, with subdomain coverage and preload-list eligibility.
// Browsers refuse to talk to the host over plain HTTP for max-age
// seconds after the FIRST visit — irreversible from the server side
// for that long, which is why we only emit in prod mode.
constexpr std::string_view kHsts =
    "max-age=31536000; includeSubDomains; preload";

// Tight default CSP. A page is also allowed the origins it loads its styles and
// fonts from: the studio's, from the same head the page was filled in with, and
// the app's (SetStyleSources, SetFontSources).
//   - default-src 'self': everything must come from our origin
//   - script-src 'self': no inline / no third-party JS
//   - style-src 'self' 'unsafe-inline': Angular Material relies on
//     inline styles; tighten when feasible. On a page, plus the origins of
//     the studio's font stylesheets and the app's own
//   - img-src 'self' data: blob:: data: covers inline base64 images the
//     SPA renders (avatars, etc.). blob: images are made by the page itself
//     from a file the person picked: @honuware/ui's image upload loads the
//     photo that way to resize it, and without blob: every JPEG and PNG upload
//     fails. For images only: a blob: script or frame would be a way in.
//   - connect-src 'self': fetch/XHR same-origin only
//   - media-src: not sent, so video and sound fall back to default-src, unless
//     the app plays video files from other sites (see kMediaSrcAnyHttps)
//   - font-src: 'self', and the origins a page's fonts come from. Not sent when
//     there are none, so fonts fall back to default-src
//   - frame-src 'self' https://www.google.com: see below
//   - frame-ancestors 'none': nobody embeds us in an iframe, unless the app
//     says which sites may (SetFrameAncestorsProvider)
//   - base-uri 'self': a page's `base` element may name our own origin and no
//     other. The built page needs one: it names its files without a leading
//     slash, and without the base a page at /account/profile would look for
//     them under /account/
//
// ⚠️ `frame-src` is a DELIBERATE WIDENING of this policy, added for the
// Location page's embedded map (Polish Phase 12.1). Two things about it:
//
//   - Without the directive an iframe falls back to `default-src 'self'`,
//     which blocks the embed outright. There is no way to embed a third-party
//     map without naming its origin here — that cost is inherent to the
//     feature, not to the way it was built.
//   - It is `frame-src`, NOT `frame-ancestors`, and the two point OPPOSITE
//     ways. `frame-src` is who WE may embed; `frame-ancestors 'none'` is who
//     may embed US, and that stays shut. Widening one does not widen the other.
//
// The allowance is exactly one other origin, and it grants that origin nothing
// beyond being rendered in a frame: it cannot reach our DOM, our cookies or
// our storage.
//
// `'self'` is there because `frame-src` replaces `default-src` for frames:
// without it our own pages could not frame each other, such as an admin page
// previewing what another site will show. A page can only be framed that way if
// its own `frame-ancestors` allows it too.
// An app with frames of its own adds them with SetFrameSources.
constexpr std::string_view kFrameSrcBase = "'self' https://www.google.com";

// For an app that calls AllowVideoFilesFromOtherSites. A media file is played and
// never run, and the page can't read what is in one from another site. What it
// does allow is a request to any https site, which is why an app has to ask.
constexpr std::string_view kMediaSrcAnyHttps = "media-src 'self' https:; ";

// Always-on baseline. Cheap, no dev side effects.
constexpr std::string_view kXContentTypeOptions = "nosniff";
constexpr std::string_view kReferrerPolicy = "strict-origin-when-cross-origin";
// What an app that never calls SetPermissionsPolicy(...) sends.
constexpr std::string_view kDefaultPermissionsPolicy =
    "camera=(), microphone=(), geolocation=()";

// True when `vary` already lists `token` (case-insensitive, comma-separated)
// or is `*`, which already covers every header.
bool VaryCovers(std::string_view vary, std::string_view token) {
    size_t start = 0;
    while (start <= vary.size()) {
        size_t comma = vary.find(',', start);
        if (comma == std::string_view::npos) comma = vary.size();
        std::string_view item = vary.substr(start, comma - start);
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1);
        if (item == "*") return true;
        if (item.size() == token.size()) {
            bool same = true;
            for (size_t i = 0; i < item.size() && same; ++i) {
                same = std::tolower(static_cast<unsigned char>(item[i])) ==
                       std::tolower(static_cast<unsigned char>(token[i]));
            }
            if (same) return true;
        }
        start = comma + 1;
    }
    return false;
}

// The origins safe to name in the policy: those NormalizeHttpsOrigin leaves as
// they are. Anything else (a keyword, a scheme alone, a second directive or
// header line, from a row edited by hand) is dropped, so a list can only ever
// add https origins.
std::vector<std::string> SafeOrigins(const std::vector<std::string>& origins) {
    std::vector<std::string> safe;
    for (const std::string& origin : origins) {
        Util::NormalizedOrigin normalized = Util::NormalizeHttpsOrigin(origin);
        if (normalized.problem.empty() && normalized.origin == origin) safe.push_back(origin);
    }
    return safe;
}

// `sources` with each of `more` that isn't there yet.
void AddMissing(std::vector<std::string>& sources, const std::vector<std::string>& more) {
    for (const std::string& source : more) {
        if (std::find(sources.begin(), sources.end(), source) == sources.end()) {
            sources.push_back(source);
        }
    }
}

// Throws, naming the `setter`, unless every one of `origins` may go in the policy.
void RequirePlainHttpsOrigins(std::string_view setter, const std::vector<std::string>& origins) {
    if (!std::all_of(origins.begin(), origins.end(), &IsPlainHttpsOrigin)) {
        throw std::invalid_argument(std::string(setter) +
            ": each source must be a plain https origin, such as "
            "https://player.example.com, with no path or wildcard");
    }
}

}  // namespace

std::string AddToVary(std::string_view existing, std::string_view token) {
    bool blank = existing.find_first_not_of(" \t") == std::string_view::npos;
    if (blank) return std::string(token);
    if (VaryCovers(existing, token)) return std::string(existing);
    return std::string(existing) + ", " + std::string(token);
}

SecurityHeaders::SecurityHeaders() = default;

void SecurityHeaders::before_handle(
    crow::request& /*req*/,
    crow::response& /*res*/,
    context& /*ctx*/) {
    // No-op. We add headers in after_handle so we cover handler-set
    // responses, error responses, and any other path that produced
    // the response object.
}

bool IsPlainHttpsOrigin(std::string_view origin) {
    constexpr std::string_view kScheme = "https://";
    if (origin.substr(0, kScheme.size()) != kScheme) {
        return false;
    }
    std::string_view host = origin.substr(kScheme.size());
    const std::size_t colon = host.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view port = host.substr(colon + 1);
        host = host.substr(0, colon);
        int number = 0;
        if (port.empty() || port.size() > 5) {
            return false;
        }
        for (char c : port) {
            if (c < '0' || c > '9') {
                return false;
            }
            number = number * 10 + (c - '0');
        }
        if (number < 1 || number > 65535) {
            return false;
        }
    }
    // Letters, digits and hyphens in labels split by single dots. Listing what
    // may be there keeps out everything that means something in a policy.
    bool labelIsEmpty = true;
    for (char c : host) {
        if (c == '.') {
            if (labelIsEmpty) {
                return false;
            }
            labelIsEmpty = true;
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '-') {
            labelIsEmpty = false;
        } else {
            return false;
        }
    }
    return !labelIsEmpty;
}

void SecurityHeaders::SetFrameSources(std::vector<std::string> origins) {
    RequirePlainHttpsOrigins("SetFrameSources", origins);
    frameSources_ = std::move(origins);
}

void SecurityHeaders::SetStyleSources(std::vector<std::string> origins) {
    RequirePlainHttpsOrigins("SetStyleSources", origins);
    appSources_.styles = std::move(origins);
}

void SecurityHeaders::SetFontSources(std::vector<std::string> origins) {
    RequirePlainHttpsOrigins("SetFontSources", origins);
    appSources_.fonts = std::move(origins);
}

std::string BuildContentSecurityPolicy(
    const std::optional<Payments::CspSources>& payment,
    const std::optional<std::vector<std::string>>& frameAncestors,
    const std::vector<std::string>& frameSources,
    bool videoFilesFromOtherSites,
    const Branding::PageSources& appSources,
    const Branding::PageSources& siteSources) {
    const Payments::CspSources sources = payment.value_or(Payments::CspSources{});
    std::vector<std::string> frames = frameSources;
    frames.insert(frames.end(), sources.frame.begin(), sources.frame.end());
    std::vector<std::string> styles = sources.style;
    AddMissing(styles, appSources.styles);
    AddMissing(styles, SafeOrigins(siteSources.styles));
    std::vector<std::string> fonts = sources.font;
    AddMissing(fonts, appSources.fonts);
    AddMissing(fonts, SafeOrigins(siteSources.fonts));
    auto directive = [](std::string_view name, std::string_view base,
                        const std::vector<std::string>& extra) {
        std::string text(name);
        text += " ";
        text += base;
        for (const std::string& source : extra) {
            text += " ";
            text += source;
        }
        return text;
    };
    std::string ancestors = "frame-ancestors 'none'";
    if (frameAncestors.has_value()) {
        ancestors = directive("frame-ancestors", "'self'", SafeOrigins(*frameAncestors));
    }
    // Only the directives a card form needs are widened by a processor,
    // frame-src by the app too, style-src and font-src by the app and the studio's
    // fonts, media-src by the app alone, and frame-ancestors by the page's own list.
    return "default-src 'self'; " +
        directive("script-src", "'self'", sources.script) + "; " +
        directive("style-src", "'self' 'unsafe-inline'", styles) + "; " +
        "img-src 'self' data: blob:; " +
        directive("connect-src", "'self'", sources.connect) + "; " +
        (videoFilesFromOtherSites ? std::string(kMediaSrcAnyHttps) : std::string()) +
        directive("frame-src", kFrameSrcBase, frames) + "; " +
        (fonts.empty() ? std::string() : directive("font-src", "'self'", fonts) + "; ") +
        ancestors + "; "
        "base-uri 'self'";
}

void SecurityHeaders::after_handle(
    crow::request& req,
    crow::response& res,
    context& ctx) {
    if (!enabled_) return;

    // Always-on headers.
    res.set_header("X-Content-Type-Options", std::string(kXContentTypeOptions));
    res.set_header("Referrer-Policy", std::string(kReferrerPolicy));
    res.set_header("Permissions-Policy",
                   permissionsPolicy_.empty() ? std::string(kDefaultPermissionsPolicy)
                                              : permissionsPolicy_);
    // The Server banner is brand-specific: emit it only when the app has opted
    // in via SetServerBanner(...). Empty (framework default) means no header.
    if (!serverBanner_.empty()) {
        res.set_header("Server", serverBanner_);
    }
    // Phase 7.2 of the security review: tell shared caches that the
    // response varies by Origin so a CORS response cached for one
    // origin doesn't get served to a request from a different origin.
    // Crow's CORSHandler does NOT add this header itself. Always-on
    // even on non-CORS responses — the header is harmless, and we'd
    // rather be wrong-by-having-it than wrong-by-not.
    //
    // ADDED to the endpoint's own Vary, never in place of it (Beta feedback
    // 14.2): site_info, the page route and robots/sitemap set
    // `Vary: X-Honuware-Site` so a shared cache keeps each site's answer
    // apart, and replacing it with `Origin` threw that away on every live
    // response.
    res.set_header("Vary", AddToVary(res.get_header_value("Vary"), "Origin"));

    // Prod-only: HSTS + CSP. Skip in test/dev so:
    //  - http://localhost dev work doesn't lock the browser into
    //    HTTPS-only mode for 1 year
    //  - tests don't have to special-case CSP-blocked inline scripts
    //    when running headless / in a sandbox
    bool isProd = false;
    try {
        isProd = Auth::ServerConfig::GetInstance().IsProdMode();
    } catch (const std::exception&) {
        // ServerConfig isn't initialized — early-startup paths and
        // some test fixtures hit this. Treat as "not prod" so we
        // don't emit prod-only headers.
        isProd = false;
    }

    if (isProd) {
        res.set_header("Strict-Transport-Security", std::string(kHsts));
        std::optional<Payments::CspSources> payment;
        if (paymentSourcesProvider_) {
            // A provider that fails (the database is down) must not take the
            // whole response with it: fall back to the policy with no processor.
            try {
                payment = paymentSourcesProvider_(req);
            } catch (const std::exception&) {
                payment.reset();
            }
        }
        std::optional<std::vector<std::string>> frameAncestors;
        if (frameAncestorsProvider_) {
            // The same for a provider that can't say who may frame the page:
            // then nobody may.
            try {
                frameAncestors = frameAncestorsProvider_(req);
            } catch (const std::exception&) {
                frameAncestors.reset();
            }
        }
        res.set_header("Content-Security-Policy",
            BuildContentSecurityPolicy(
                payment, frameAncestors, frameSources_, videoFilesFromOtherSites_,
                ctx.pageSources.has_value() ? appSources_ : Branding::PageSources{},
                ctx.pageSources.value_or(Branding::PageSources{})));
        // The list is in this header and not in the body the ETag was made
        // from. A shared cache that revalidated its copy would be told 304 and
        // could go on serving the old list, so a site taken off it could still
        // frame the page. With no ETag each copy is fetched whole.
        if (frameAncestors.has_value()) res.headers.erase("ETag");
    }
}

}  // namespace Endpoints
