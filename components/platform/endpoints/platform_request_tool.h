#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "endpoints/assistant_service.h"
#include "sql_util/database_common.h"

namespace Endpoints {

inline constexpr const char* kPlatformRequestToolName = "platform_send_request";

// "Does the site do this?" (Adding an AI Helpdesk, P10.5 and P10.6). Gives the
// studio's staff and admins two things more than `parts` does, and changes nothing
// for members and visitors:
//
//   - what to do when they ask whether the website does something: the steps when
//     a guide or a tool shows it does, and otherwise to say so plainly and offer
//     to send it to the platform team. It goes ahead of the knowledge text;
//   - the tool that sends it, platform_send_request, last in their list. Confirmed,
//     it posts to /api/assistant/platform_requests (endpoints/platform_requests.h).
//
// An application wraps its parts in it as it installs them:
//
//   InstallAssistant(webApp, config, client, WithPlatformRequests(std::move(parts)));
//
// Nothing a tool returned can be sent. The model only says which of the person's
// messages to send, and the words are read from what they typed. The card holds
// the whole request, and Confirm sends the card's, whatever has happened since:
//   {"title", "class": "notifies", "text", "request": {"kind", "words", "page"}}
AssistantParts WithPlatformRequests(AssistantParts parts);

// What the person typed in the messages `countingBack` names, 1 being their latest,
// in the order they typed them. `rows` is the conversation, in order. A message
// that only repeats a button the assistant offered (page_show_choices) is left
// out: its words are the assistant's, and may have come from a tool's result.
// `earlierReplies` are replies from the person's earlier conversations, whose
// buttons count too: tapping one after its conversation is over starts a new one.
std::string TypedWords(const KeyValueTableArray& rows, const KeyValueTableArray& earlierReplies,
    const std::vector<int64_t>& countingBack);

}  // namespace Endpoints
