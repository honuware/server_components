#pragma once

#include <cstdint>

#include <crow.h>

class EndpointAuthHelper;

// The assistant's routes (Adding an AI Helpdesk, P3.5). Everyone but the person
// who has the conversation is kept out:
//   401  signed out;
//   403  code "assistant_unavailable": the assistant isn't set up on this server,
//        the studio hasn't switched it on for the person's group, or the account
//        isn't one it is for. Only `status` answers then;
//   404  a conversation, card or reply that is someone else's, or nobody's.
// Every POST needs the CSRF header, like the rest of the API.
namespace Endpoints {

// GET /api/assistant/status: {"available": false}, or with true the panel's
// name, the notice (its text and version, and whether this person still has to
// see it), and how many messages they have left or which limit they're at.
void GetAssistantStatus(EndpointAuthHelper& helper, crow::response& resp);

// POST /api/assistant/notice {"version"}: the person pressed Got it. 409
// "assistant_notice_changed" when that isn't the current version.
void PostAssistantNotice(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/assistant/conversations: an empty one, {"conversation_id"}.
void PostAssistantConversation(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/assistant/conversations/:id: what was said, and the card still
// waiting for an answer, for a page that was reloaded.
void GetAssistantConversation(
    EndpointAuthHelper& helper, crow::response& resp, int64_t conversationId);

// GET /api/assistant/routes: the pages, forms and anchors the person may use.
void GetAssistantRoutes(EndpointAuthHelper& helper, crow::response& resp);

// POST /api/assistant/messages/:id/feedback {"feedback": "up", "down" or null,
// "note"}: on a reply of the person's own.
void PostAssistantFeedback(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t messageId);

// The next two hand the turn to the assistant's threads and answer later, with
// DeferredResponse: they return true when they have, and `resp` is then not the
// caller's to touch or to end. False: `resp` holds the answer.

// POST /api/assistant/conversations/:id/messages {"text", "page"}
// (Assistant::ReadPageContext has the page's fields).
//   409  "assistant_notice_required": they haven't pressed Got it on the current
//        notice. Nothing is sent to the model.
//   429  "assistant_limit", with "limit" and "resets_us".
//   503  "assistant_busy". The message isn't kept or counted.
bool PostAssistantMessage(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t conversationId);

// POST /api/assistant/actions/:id/confirm and /cancel {"page"}.
//   409  "assistant_card_answered" or "assistant_card_expired".
//   503  "assistant_busy". The card still waits.
bool PostAssistantCardAnswer(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t actionId, bool confirm);

}  // namespace Endpoints
