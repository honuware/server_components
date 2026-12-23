#pragma once

#include <cstdint>

#include <crow.h>

class EndpointAuthHelper;

// What a studio's staff ask the people who build the site, and the answers
// (Adding an AI Helpdesk, P10.6 and P10.7). The requests of every studio are kept
// with the platform's own site, the one HONUWARE_PLATFORM_SITE_KEY names
// (business_logic/tenancy/platform_site.h); unset, each site keeps its own.
//
// Every route: 401 signed out, 403 for anyone it isn't for. Every POST needs the
// CSRF header, like the rest of the API.
//
// A request, as the lists and the answers give it: {"id", "kind" ("question" or
// "feature_request"), "words", "page", "sender_name", "sender_role", "created_us",
// "status" ("new", "answered", "approved", "declined", "filed" or "shipped"),
// "answer", "answered_us"}. The sender's email address is never given.
namespace Endpoints {

// The two on a studio's own site. 503 "platform_unavailable" when this server
// can't reach the platform's site: nothing is kept anywhere else instead.

// POST /api/assistant/platform_requests {"kind", "words", "page"}, for the
// studio's staff and admins: the assistant's platform_send_request posts here.
// The studio, and the sender's name, role and address, come from the session.
// Answers {"id", "status"}. It is the one route that writes to another site's
// database, and all it writes there is this row.
void PostAssistantPlatformRequest(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/assistant/platform_requests?before=<id>, for the studio's admins: its
// own requests, newest first, {"requests", "more"}. `before` is the last id of the
// page before.
void GetAssistantPlatformRequests(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// The four on the platform's own site, for its admins. On any other site they are
// 403 "not_platform_site", for its admins too.

// GET /api/platform/requests?before=<id>: every studio's, newest first, each with
// "studio_name" and "site_key" as well.
void GetPlatformRequests(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// Each answers a new request once, emails its sender, and gives the request back.
//   404  there is no such request;
//   400  it's of the other kind, or the text is missing or too long;
//   409  "platform_request_answered": it isn't new any more.
// POST /api/platform/requests/:id/reply {"answer"}: a question.
void PostPlatformRequestReply(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp, int64_t id);
// POST /api/platform/requests/:id/approve {}: a feature request.
void PostPlatformRequestApprove(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp, int64_t id);
// POST /api/platform/requests/:id/decline {"reason"}: a feature request. The
// reason is required.
void PostPlatformRequestDecline(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp, int64_t id);

}  // namespace Endpoints
