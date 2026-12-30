#pragma once

#include <string>
#include <vector>

namespace Branding {

// The other sites a page loads its styles and fonts from, as origins
// ("https://fonts.example"), each listed once. The page's security policy has to
// name them, or the browser refuses to load them (endpoints/security_headers.h).
struct PageSources {
    std::vector<std::string> styles;
    std::vector<std::string> fonts;
};

}  // namespace Branding
