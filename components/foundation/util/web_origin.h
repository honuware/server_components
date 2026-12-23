#pragma once

#include <string>
#include <string_view>

namespace Util {

// What NormalizeHttpsOrigin made of a website address. Exactly one of the two
// is filled in.
struct NormalizedOrigin {
    // "https://partner.example", or "https://partner.example:8443". Empty when
    // the address was refused.
    std::string origin;
    // Why it was refused, as the end of a sentence about the address ("must
    // start with https://"). Empty when it was accepted.
    std::string problem;
};

// Turns a website address as a person typed it into its origin: the scheme,
// host and port, and nothing else.
//
//   - Spaces and tabs around it are dropped, and a bare host gets https://.
//   - A path, query or fragment is dropped.
//   - The host is lower-cased, and loses one trailing dot.
//   - A port from 1 to 65535 is kept, except 443, which is what https means
//     without one.
//
// Only https:// names are accepted. The host is checked against what a host
// name may hold (letters, digits, '-' and '.'), not against a list of known bad
// characters, so an accepted origin is safe to put in a response header or a
// Content-Security-Policy as it is: it can't hold a wildcard, a quote, a space,
// a ';' or a line break. An international name has to be typed in its xn-- form.
//
// An accepted origin given back to this function comes back unchanged.
NormalizedOrigin NormalizeHttpsOrigin(std::string_view typed);

}  // namespace Util
