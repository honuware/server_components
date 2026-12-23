#include "util/web_origin.h"

#include <cstddef>
#include <optional>
#include <utility>

#include "util/types.h"

namespace Util {
namespace {

constexpr std::string_view kNotHttps = "must start with https://";
constexpr std::string_view kWildcard = "can't use a wildcard";
constexpr std::string_view kUserName = "can't include a user name";
constexpr std::string_view kIpAddress = "must be a name, not an IP address";
constexpr std::string_view kNotAWebsite = "isn't a website address";

constexpr size_t kMaxHostLength = 253;
constexpr size_t kMaxLabelLength = 63;
constexpr int kMaxPort = 65535;
constexpr int kHttpsPort = 443;

NormalizedOrigin Refused(std::string_view problem) {
    return {.origin = "", .problem = std::string(problem)};
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

bool IsHostCharacter(char c) { return (c >= 'a' && c <= 'z') || IsDigit(c) || c == '-'; }

bool IsAllDigits(std::string_view text) {
    for (char c : text) {
        if (!IsDigit(c)) return false;
    }
    return !text.empty();
}

// A browser reads a host whose last label is a number as an IPv4 address, and
// it counts hexadecimal ("0x1") as a number too.
bool IsNumber(std::string_view label) {
    if (IsAllDigits(label)) return true;
    if (!label.starts_with("0x")) return false;
    return label.find_first_not_of("0123456789abcdef", 2) == std::string_view::npos;
}

std::optional<int> ParsePort(std::string_view text) {
    if (!IsAllDigits(text)) return std::nullopt;
    int port = 0;
    for (char c : text) {
        port = port * 10 + (c - '0');
        if (port > kMaxPort) return std::nullopt;
    }
    if (port == 0) return std::nullopt;
    return port;
}

// Why `host` (already lower-cased) isn't a host name, or empty when it is one.
std::string_view HostProblem(std::string_view host) {
    if (host.size() > kMaxHostLength) return kNotAWebsite;
    size_t labels = 0;
    std::string_view lastLabel;
    size_t start = 0;
    while (start <= host.size()) {
        size_t dot = host.find('.', start);
        if (dot == std::string_view::npos) dot = host.size();
        std::string_view label = host.substr(start, dot - start);
        if (label.empty() || label.size() > kMaxLabelLength) return kNotAWebsite;
        if (label.front() == '-' || label.back() == '-') return kNotAWebsite;
        for (char c : label) {
            if (!IsHostCharacter(c)) return kNotAWebsite;
        }
        ++labels;
        lastLabel = label;
        start = dot + 1;
    }
    if (labels < 2) return kNotAWebsite;
    if (IsNumber(lastLabel)) return kIpAddress;
    return {};
}

}  // namespace

NormalizedOrigin NormalizeHttpsOrigin(std::string_view typed) {
    size_t first = typed.find_first_not_of(" \t");
    if (first == std::string_view::npos) return Refused(kNotAWebsite);
    std::string_view text = typed.substr(first, typed.find_last_not_of(" \t") - first + 1);

    // A "://" after the first '/', '?' or '#' belongs to the path or the query
    // of a bare host ("partner.example?from=http://a.example"), not to a scheme.
    std::string_view rest = text;
    size_t schemeEnd = text.find("://");
    if (schemeEnd != std::string_view::npos && schemeEnd < text.find_first_of("/?#")) {
        if (StringToLower(text.substr(0, schemeEnd)) != "https") return Refused(kNotHttps);
        rest = text.substr(schemeEnd + 3);
    }
    if (text.find('*') != std::string_view::npos) return Refused(kWildcard);

    std::string_view hostAndPort = rest.substr(0, rest.find_first_of("/?#"));
    if (hostAndPort.find('@') != std::string_view::npos) return Refused(kUserName);
    if (hostAndPort.starts_with('[')) return Refused(kIpAddress);

    std::optional<int> port;
    size_t colon = hostAndPort.find(':');
    if (colon != std::string_view::npos) {
        port = ParsePort(hostAndPort.substr(colon + 1));
        if (!port.has_value()) return Refused(kNotAWebsite);
    }

    std::string host = StringToLower(hostAndPort.substr(0, colon));
    if (host.ends_with('.')) host.pop_back();
    std::string_view problem = HostProblem(host);
    if (!problem.empty()) return Refused(problem);

    std::string origin = "https://" + host;
    if (port.has_value() && *port != kHttpsPort) origin += ":" + std::to_string(*port);
    return {.origin = std::move(origin), .problem = ""};
}

}  // namespace Util
