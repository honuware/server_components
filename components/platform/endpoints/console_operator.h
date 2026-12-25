#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <crow.h>

class EndpointAuthHelper;

// The gates of the platform's console: the pages of the platform's own site from
// which its administrators run every client's.
namespace Endpoints {

struct ConsoleOperator {
    int64_t personId = 0;   // on the platform's site
    std::string name;
    std::string email;
    std::string sessionToken;
};

// THE ONE CHECK of every console route: the person is signed in, this is the
// platform's own site, they're an administrator there, and they've typed a right
// code for this session (business_logic/console/operator_code_check.h). Otherwise
// std::nullopt, with the answer written:
//   401  signed out;
//   403  "not_platform_site": any site but the one HONUWARE_PLATFORM_SITE_KEY
//        names. Unset, no site is: the console is only on a server with many
//        sites, one of which is the platform's. (Studio Requests' routes have a
//        rule of their own, where unset means every site.)
//   403  not an administrator, or a support session;
//   403  "console_code_needed": the code hasn't been typed, or it has run out;
//   503  "console_unavailable": the server has no Tenancy::ControlAccess.
//
// Which site this is comes from the control database, who the person is from the
// platform site's own, and the code from the control database again. Nothing in a
// client's database is read, so nothing written there can pass it.
//
// It runs transactions on both databases: call it with none open, before the
// route's own.
std::optional<ConsoleOperator> RequireConsoleOperator(
    EndpointAuthHelper& helper, crow::response& resp);

// The same but for the code: for the routes that set the code up and check it,
// and no others.
std::optional<ConsoleOperator> RequirePlatformAdministrator(
    EndpointAuthHelper& helper, crow::response& resp);

// Whether the request came to the platform's own site, as above. Writes the 403
// when it didn't.
bool RequirePlatformSite(EndpointAuthHelper& helper, crow::response& resp);

}  // namespace Endpoints
