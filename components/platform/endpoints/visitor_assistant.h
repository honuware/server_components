#pragma once

#include <cstdint>

#include <crow.h>

class EndpointAuthHelper;

// The assistant's routes for people who aren't signed in (Adding an AI Helpdesk,
// Phase 12), apart from /api/assistant so that all of those still answer 401
// signed out. Who is asking is a signed cookie (assistant_visitor_cookie.h),
// given when they press Got it on the notice, and none is set before.
//   403  code "assistant_unavailable": the assistant or its visitors' half isn't
//        set up on this server, the studio hasn't switched visitors on, or the
//        person is signed in. Only `status` answers then;
//   404  a conversation or reply that isn't this cookie's;
//   409  code "assistant_notice_required": no cookie, or the notice has changed.
// The answers have the shape of /api/assistant's, so one panel shows both. The
// POSTs need no CSRF header, as there is no session (csrf_guard.cpp), but take
// only an application/json body.
namespace Endpoints {

// GET /api/visitor_assistant/status: {"available": false}, or with true the
// panel's name, the notice and what's left, as GetAssistantStatus has them.
void GetVisitorAssistantStatus(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/visitor_assistant/routes: the public pages, and the hand-off's form.
void GetVisitorAssistantRoutes(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/visitor_assistant/notice {"version"}: they pressed Got it. Sets the
// cookie. 409 "assistant_notice_changed"; 429 "assistant_limit" when too many
// new visitors came from their network address today.
void PostVisitorAssistantNotice(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/visitor_assistant/conversations: an empty one, {"conversation_id"}.
void PostVisitorAssistantConversation(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/visitor_assistant/conversations/:id: what was said, for a page that
// was reloaded.
void GetVisitorAssistantConversation(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t conversationId);

// POST /api/visitor_assistant/messages {"conversation_id", "text", "page"}.
// Answers later, as PostAssistantMessage does: true when it has the response.
//   429  "assistant_limit", with "limit" and "resets_us". "address_day" and
//        "address_month" are what everyone on the network address sent together.
//   503  "assistant_busy". The message isn't kept or counted.
bool PostVisitorAssistantMessage(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/visitor_assistant/feedback {"message_id", "feedback": "up", "down"
// or null, "note"}.
void PostVisitorAssistantFeedback(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/visitor_assistant/end: ends this browser's conversations,
// {"ended": how many}. The one route that also answers someone signed in: the
// app calls it when they sign in, so signing out again doesn't bring back what
// was said before.
void PostVisitorAssistantEnd(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

}  // namespace Endpoints
