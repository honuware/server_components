#include "util/bind_address.h"

#include <cstdlib>
#include <stdexcept>

#include <boost/asio/ip/address_v6.hpp>
#include <boost/system/error_code.hpp>

namespace Util {

namespace {

// Four decimal numbers 0-255, separated by dots, nothing else. Checked by hand
// rather than through Boost: on Windows Boost parses with the system's lenient
// parser, which takes "1.2.3" as 1.2.0.3 and "127.0.0.1:18080" as an address
// with a port, while Linux refuses both. The rule must not depend on the
// platform the server was built for.
bool IsIpv4Address(const std::string& value) {
    int parts = 0;
    std::size_t start = 0;
    for (;;) {
        std::size_t end = value.find('.', start);
        std::string part = value.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part.size() > 3) return false;
        for (char c : part) {
            if (c < '0' || c > '9') return false;
        }
        if (std::stoi(part) > 255) return false;
        ++parts;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return parts == 4;
}

// Only hex digits, colons and dots (an embedded IPv4 tail) reach Boost, so a
// bracketed "[::1]:80", a zone or a port can't; Boost then checks the shape.
bool IsIpv6Address(const std::string& value) {
    for (char c : value) {
        bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex && c != ':' && c != '.') return false;
    }
    boost::system::error_code error;
    boost::asio::ip::make_address_v6(value, error);
    return !error;
}

}  // namespace

bool IsIpAddress(const std::string& value) {
    if (value.empty()) {
        return false;
    }
    if (value.find(':') != std::string::npos) {
        return IsIpv6Address(value);
    }
    return IsIpv4Address(value);
}

std::string ReadBindAddress() {
    // No legacy KNOTTYYOGA_* name: this variable was born HONUWARE_*, so the
    // plain getenv is the whole lookup (GetEnvWithFallback would need a
    // fallback name that never existed).
    const char* value = std::getenv(kBindAddressEnvVar);
    if (value == nullptr || value[0] == '\0') {
        return kDefaultBindAddress;
    }
    std::string address(value);
    if (!IsIpAddress(address)) {
        throw std::runtime_error(
            std::string(kBindAddressEnvVar) + " must be an IP address such as "
            "127.0.0.1 or 0.0.0.0, not '" + address + "'");
    }
    return address;
}

}  // namespace Util
