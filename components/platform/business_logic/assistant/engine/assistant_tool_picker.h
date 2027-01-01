#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/assistant/assistant_tier.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_tool.h"
#include "util/claude/claude_messages.h"

namespace Assistant {

// Which of a person's tools a message needs (Making the AI Helpdesk Useful, 8.1),
// asked in a short request of its own before the model answers. The request's
// `tools` have them all, most of them deferred; the areas of the ones picked are
// then loaded by a system message in the chat, where they stay. What isn't loaded
// is still there for Claude's own tool search to find.

// As much as is read of a tool's description, one line of the chat (its start and its
// end), and the chat. The person's last words and an answer to pick for are read whole.
inline constexpr size_t kLongestToolStart = 220;
inline constexpr size_t kLongestPickLine = 1'500;
inline constexpr size_t kLongestPickChat = 6'000;

// Who is asking, now and the page they're on.
std::string WhoAndWhereText(
    Tier tier, int64_t nowUs, std::string_view timeZone, const PageContext& page);

struct ToolPick {
    std::string whoAndWhere;
    // The chat so far, the person's last words included.
    std::vector<Claude::Message> messages;
    // An answer, not shown yet, that says something can't be done. Empty before
    // there is one.
    std::string answer;
};

// Names nobody's tools but the ones in `tools`, which are the person's own. The
// person's last words are a message by themselves, after everything else.
Claude::MessagesRequest PickToolsRequest(const ToolSet& tools, const ToolPick& pick);

// The names in the reply that are the person's tools, however it's laid out. Any
// other name is nobody's, or not theirs, and is left out.
std::set<std::string> PickedTools(std::string_view reply, const ToolSet& tools);

// The deferred tools that the chat has loaded: by its system messages, or found by
// Claude's search.
std::set<std::string> LoadedTools(const std::vector<Claude::Message>& messages);

// Whether an answer says that something can't be done or couldn't be found, by its
// words, in English. One taken for such by mistake costs a picking call, and another
// answer at most.
bool SaysItCant(std::string_view answer);

// For a model that gets more tools after an answer like that. It's in a user
// message, so it says whose words it is.
extern const std::string_view kNowHasMoreTools;

}  // namespace Assistant
