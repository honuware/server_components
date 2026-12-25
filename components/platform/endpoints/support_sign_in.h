#pragma once

#include <crow.h>

class EndpointAuthHelper;

// How the platform's operators open a client's site as support
// (business_logic/console/support_sign_in.h).
namespace Endpoints {

// POST /api/platform/support_sign_ins {"site_key", "reason"}, on the platform's own
// site, with the console open (RequireConsoleOperator): {"url", "expires_us"}, an
// address on the client's own domain that works once, for 60 seconds. A page opens
// it in a new tab with rel="noopener", and keeps it nowhere.
//   400  "support_reason_needed": the reason isn't 10 to 500 characters;
//   400  "support_platform_site": the platform's own site;
//   404  "unknown_site": there's no such active site;
//   409  "site_has_no_address": it has no active primary domain.
void PostPlatformSupportSignIn(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/support/sign_in {"token"}, on the client's site: swaps the token for a
// session as that site's support person, and answers {"until_us"}. Public: the
// token is the credential. Signing out (/api/logout) ends the visit.
//   410  "support_link_used" or "support_link_expired";
//   404  "support_link_unknown": anything else, another site's token included.
void PostSupportSignIn(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/support/visits, for the site's own administrators: when the platform's
// support opened the site and signed out, from its auth_events, newest first.
//   {"events": [{"id", "kind": "started", "when_us", "operator", "reason", "until_us"},
//               {"id", "kind": "ended", "when_us"}], "more"}
// A hundred at a time; "?before=<id>" gives the ones before that. A visit nobody
// signed out of has no "ended": it ended at "until_us".
void GetSupportVisits(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

}  // namespace Endpoints
