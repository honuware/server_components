#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace Util {

// Whether `name` is a website's domain written the one way we store it: lower
// case, with no scheme, port, path or trailing dot, at most 253 characters, each
// label 1 to 63 letters, digits or inner hyphens. "localhost" and an IPv4
// address pass. An international name has to be in its xn-- form.
bool IsDomainName(std::string_view name);

// The domain a request's Host header names, as IsDomainName wants it: the port
// and one trailing dot removed, lower-cased. std::nullopt when the header is
// empty or holds anything else (an IPv6 address, a path, a second port), so a
// strange value matches no site instead of being tidied into one.
std::optional<std::string> DomainFromHostHeader(std::string_view host);

}  // namespace Util
