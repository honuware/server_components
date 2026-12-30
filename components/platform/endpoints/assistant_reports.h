#pragma once

#include <cstdint>

#include <crow.h>

class EndpointAuthHelper;

// What the studio's admins see of the assistant on Manage > Helpdesk (Adding an
// AI Helpdesk, P10.1): what it cost and who used it, and the conversations people
// flagged, and which went wrong. Also where they set what it may cost them
// (P11.4). 401 signed out, 403 for anyone but an admin. They answer whether or not
// the assistant is switched on, so an admin can look before turning it on again.
namespace Endpoints {

// GET /api/assistant/usage. No text, and nobody's name:
// {"month_date_us", "resets_us",
//  "budget": {"cents", "spent_micros", "alerted_80", "alerted_100"},
//  "groups": [{"tier", "enabled", "messages", "group_monthly_messages",
//              "monthly_messages", "people_at_monthly_limit"}],
//  "months": [{"month_date_us", "messages", "conversations", "refusals", "cost_micros",
//              "extra_messages", "extra_charge_micros", "extra_charge_cents",
//              "tiers": [{"tier", and the first four}]}],
//  "tools": [{"name", "calls", "refusals"}],
//  "allowance": {"included_messages", "messages", "included_used", "included_left",
//                "extra_messages", "extra_left", "extra_charge_micros",
//                "extra_charge_cents", "extra_price_cents_per_thousand",
//                "extra_charge_limit_cents", "extra_messages_at_limit", "resting"}}
// `groups` and `tools` are this month's. `months` is this month and the twelve
// before it, newest first, every one there. A limit that isn't set is null, and
// so is the count of people at it. cost_micros and spent_micros are millionths of
// a US dollar.
//
// A studio whose plan includes messages (P11.4) has `allowance`, and `budget` is
// null: that one is the platform's safety net, which it doesn't see. Any other
// has `budget`, and `allowance` is null. `messages` are all this month's,
// `extra_messages` the ones beyond the plan, and `extra_messages_at_limit` what
// the limit buys in a month at today's price. A month's extra_charge_cents is
// what to put on the studio's bill: whole cents, rounded down.
void GetAssistantUsage(EndpointAuthHelper& helper, crow::response& resp);

// PUT /api/assistant/extra_charge_limit, {"cents": 2000}: the most the studio
// will be charged each month for messages beyond its plan. Recorded in
// auth_events, and emailed to every admin. Answers {"cents"}. 400 for what isn't
// an amount from 0 to 100000, 409 "assistant_limit_below_used" below what this
// month has already cost, and 409 "assistant_no_allowance" for a studio whose plan
// has no allowance.
void PutAssistantExtraChargeLimit(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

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

// The conversations that went wrong, whether or not the studio shares flagged
// ones: none of anybody's words, and nobody's name.

// GET /api/assistant/troubled?before=<id>: newest first, {"conversations": [{"id",
// "tier", "created_us", "last_message_us", "troubles", "tools", "readable"}], "more"}.
// `troubles` are the kAssistantTrouble* of db_schema/assistant_tables.h, and
// "thumbs_down" for a flagged one, which only a studio that shares those says of
// anyone's but the admin's own. `tools` are the names of the site's tools it
// called, each once. `readable`: whether the next route answers for it.
void GetAssistantTroubled(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// GET /api/assistant/troubled/:id: one, with "messages" as a flagged one has them.
// Only the admin's own conversation, or a flagged one while the studio shares
// those. 404 for any other, the same as for one that isn't there: the site tells
// people that admins can't read them.
void GetAssistantTroubledConversation(
    EndpointAuthHelper& helper, crow::response& resp, int64_t conversationId);

}  // namespace Endpoints
