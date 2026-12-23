#pragma once

#include <cstdint>

#include <crow.h>

class EndpointAuthHelper;

// What the studio's admins see of the assistant on Manage > Helpdesk (Adding an
// AI Helpdesk, P10.1): what it cost and who used it, and the conversations people
// flagged. 401 signed out, 403 for anyone but an admin. They answer whether or not
// the assistant is switched on, so an admin can look before turning it on again.
namespace Endpoints {

// GET /api/assistant/usage. No text, and nobody's name:
// {"month_date_us", "resets_us",
//  "budget": {"cents", "spent_micros", "alerted_80", "alerted_100"},
//  "groups": [{"tier", "enabled", "messages", "group_monthly_messages",
//              "monthly_messages", "people_at_monthly_limit"}],
//  "months": [{"month_date_us", "messages", "conversations", "refusals", "cost_micros",
//              "tiers": [{"tier", and the same four}]}],
//  "tools": [{"name", "calls", "refusals"}],
//  "allowance": null}
// `groups` and `tools` are this month's. `months` is this month and the twelve
// before it, newest first, every one there. A limit that isn't set is null, and
// so is the count of people at it. cost_micros and spent_micros are millionths of
// a US dollar. `allowance` stays null until a studio's plan has one (P11.4).
void GetAssistantUsage(EndpointAuthHelper& helper, crow::response& resp);

// Conversations with a thumbs-down on a reply, and only while the studio has
// assistant_share_flagged on: with it off, both are 403 "assistant_sharing_off".

// GET /api/assistant/flagged?before=<id>: newest first, {"conversations": [{"id",
// "tier", "created_us", "last_message_us", "flags"}], "more"}.
void GetAssistantFlagged(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/assistant/flagged/:id: one, with "messages": [{"role", "text",
// "created_us", "feedback", "note"}], what the person saw. 404 for one nobody
// flagged, the same as for one that isn't there.
void GetAssistantFlaggedConversation(
    EndpointAuthHelper& helper, crow::response& resp, int64_t conversationId);

}  // namespace Endpoints
