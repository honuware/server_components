#pragma once

#include <string>

class EndpointAuthHelper;

namespace Endpoints {

// Helpdesk P11.3. With two studios' helpdesks on, Claude has to be told which
// one each request is for (assistant_user_profile_id), so a second can't be
// switched on while either has no profile.
//
// "" when this request's site may switch its helpdesk on, or what to tell the
// admin. Whatever saves the settings calls it before it switches the first group
// on. It looks at the server's other active sites, and refuses when it can't.
//
// Never call it with a transaction open: it opens one on each site, this one
// included, and a site may have a single connection.
std::string SecondStudioProblem(EndpointAuthHelper& helper);

}  // namespace Endpoints
