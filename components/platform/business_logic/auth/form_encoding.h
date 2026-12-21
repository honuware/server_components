#pragma once

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Auth {

// application/x-www-form-urlencoded, which is also the shape of a URL's query
// string. VAMP Phase 22's sign-in speaks it to the providers (the token swap
// is a form POST) and to the browser (the return redirect is a query string).

// Parses `a=b&c=d` (a leading `?` is allowed). "+" is a space, %XX is a byte.
// A pair with bad percent-encoding is dropped. The first of a repeated name
// wins, so a request can't override a value we read first.
std::map<std::string, std::string> ParseFormEncoded(std::string_view text);

// Builds `a=b&c=d`, encoding every value that needs it.
std::string BuildFormEncoded(
    const std::vector<std::pair<std::string, std::string>>& pairs);

}  // namespace Auth
