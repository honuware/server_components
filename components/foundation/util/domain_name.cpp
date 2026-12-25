#include "domain_name.h"

#include <algorithm>

namespace Util {
namespace {

constexpr size_t kMaxNameLength = 253;
constexpr size_t kMaxLabelLength = 63;

// ASCII only: std::isalnum and std::tolower answer by the process's locale.
bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsLowerLetterOrDigit(char c) { return IsDigit(c) || (c >= 'a' && c <= 'z'); }

bool IsLabel(std::string_view label) {
    if (label.empty() || label.size() > kMaxLabelLength ||
        label.front() == '-' || label.back() == '-') {
        return false;
    }
    return std::all_of(label.begin(), label.end(),
        [](char c) { return c == '-' || IsLowerLetterOrDigit(c); });
}

}  // namespace

bool IsDomainName(std::string_view name) {
    if (name.empty() || name.size() > kMaxNameLength) {
        return false;
    }
    while (true) {
        const size_t dot = name.find('.');
        if (!IsLabel(name.substr(0, dot))) {
            return false;
        }
        if (dot == std::string_view::npos) {
            return true;
        }
        name.remove_prefix(dot + 1);
    }
}

std::optional<std::string> DomainFromHostHeader(std::string_view host) {
    const size_t colon = host.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), IsDigit)) {
            return std::nullopt;
        }
        host = host.substr(0, colon);
    }
    if (!host.empty() && host.back() == '.') {
        host.remove_suffix(1);
    }
    std::string domain(host);
    for (char& c : domain) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    if (!IsDomainName(domain)) {
        return std::nullopt;
    }
    return domain;
}

}  // namespace Util
