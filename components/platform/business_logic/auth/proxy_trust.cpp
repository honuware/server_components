#include "proxy_trust.h"

#include <charconv>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "util/env.h"
#include "util/types.h"

namespace Auth {

bool ProxyTrustEnabled() {
    // Canonical HONUWARE_* name first, legacy KNOTTYYOGA_* as fallback (Phase 1.1).
    const char* val = Util::GetEnvWithFallback(
        "HONUWARE_TRUST_PROXY", "KNOTTYYOGA_TRUST_PROXY");
    if (val == nullptr || val[0] == '\0') return false;
    std::string lower = StringToLower(val);
    return lower == "1" || lower == "true";
}

std::string ResolveViewerScheme(const crow::request& req) {
    if (!ProxyTrustEnabled()) return "";
    return StringTrim(req.get_header_value("X-Forwarded-Proto"));
}

int TrustedProxyHops() {
    const char* val = std::getenv(kTrustedProxyHopsEnvVar);
    if (val == nullptr) return kDefaultTrustedProxyHops;
    std::string trimmed = StringTrim(val);
    if (trimmed.empty()) return kDefaultTrustedProxyHops;
    int hops = 0;
    const char* end = trimmed.data() + trimmed.size();
    auto [parsedTo, error] = std::from_chars(trimmed.data(), end, hops);
    if (error != std::errc() || parsedTo != end || hops < 1) {
        return kDefaultTrustedProxyHops;
    }
    return hops;
}

std::string ResolveViewerIp(const crow::request& req) {
    if (!ProxyTrustEnabled()) return "";
    std::string forwarded(req.get_header_value("X-Forwarded-For"));
    if (forwarded.empty()) return "";

    // Each proxy APPENDS the address it saw to whatever X-Forwarded-For
    // arrived, so the list reads "<whatever the caller wrote>, <added by
    // the farthest trusted proxy>, ..., <added by the nearest>". Only the
    // entries our own proxies added can be believed: the viewer is the
    // one TrustedProxyHops() from the right. Everything to its left was
    // written by the caller, who can put any address there.
    std::vector<std::string> entries;
    std::string_view view(forwarded);
    while (true) {
        auto comma = view.find(',');
        entries.push_back(StringTrim(view.substr(0, comma)));
        if (comma == std::string_view::npos) break;
        view.remove_prefix(comma + 1);
    }

    // Fewer entries than trusted hops: every entry was added by one of
    // our proxies, and the left-most is the farthest one's view.
    size_t hops = static_cast<size_t>(TrustedProxyHops());
    size_t index = entries.size() > hops ? entries.size() - hops : 0;
    return entries[index];
}

std::string ResolveClientIp(const crow::request& req) {
    // Trusted proxy: ResolveViewerIp returns the X-Forwarded-For entry
    // our own proxy added (the actual viewer). When unset, fall through
    // to Crow's connection peer.
    std::string viewer = ResolveViewerIp(req);
    if (!viewer.empty()) return viewer;

    // No trusted proxy → use the connection peer address. When tests
    // synthesize a crow::request without a real socket, this is empty;
    // the gate / recorder treat empty as "skip the per-IP path".
    return req.remote_ip_address;
}

}  // namespace Auth
