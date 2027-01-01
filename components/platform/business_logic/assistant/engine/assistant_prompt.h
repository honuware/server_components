#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "util/claude/claude_config.h"
#include "util/claude/claude_messages.h"
#include "util/json_value.h"
#include "util/types.h"

namespace Assistant {

// Everything the model is sent besides the tools. The order never changes
// (Adding an AI Helpdesk, 3.1): the tools, the system blocks, then messages that
// are only ever added to, so each request begins with the one before it.

// ---- The system blocks ----

// The first one: what the assistant does and doesn't do, on any site. It names no
// tool but the platform's own.
std::string RulesText(std::string_view studioName);

// The blocks as one JSON text, to keep with the conversation, and back again. The
// tools and all the blocks are cached together for an hour. `shared`
// (AssistantContextProvider::SharedText) goes first, and is cached with the tools
// for as long by itself too; empty leaves everything as it is without one.
std::string SystemJson(const std::vector<std::string>& blocks, std::string_view shared = "");
std::vector<Claude::SystemBlock> SystemBlocks(std::string_view systemJson);
// What the model is told of the site, `blocks` but for the rules: the shared text
// and the studio's own.
std::string KnowledgeIn(const std::vector<Claude::SystemBlock>& blocks);

// ---- The notice before the first message (5.3) ----

// Raise it whenever NoticeText's wording changes: everyone is then asked once
// more.
inline constexpr int kNoticeWording = 1;

// The version a person's Got it is kept under. It changes with where messages
// are sent as well, since that is what they agreed to.
int NoticeVersion(Claude::Source source);

std::string NoticeText(std::string_view displayName, std::string_view studioName,
    int64_t retentionDays, Claude::Source source);

// ---- What the browser says about the page (3.9) ----

struct PageContext {
    struct CartLine {
        std::string what;
        std::string when;
        std::string price;
    };
    struct Failure {
        std::string action;
        std::string reason;
    };
    std::string route;  // empty: not a page the person's catalog has
    std::string title;
    std::string path;
    std::string form;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<CartLine> cart;
    std::vector<Failure> failures;  // last turn's actions it couldn't do
};

// Reads {"route","title","path","form","fields":{name: text},
// "cart":[{"what","when","price"}],"failures":[{"action","reason"}]}, keeping
// only what fits: a page and a form of `mine` (with only the form's own fields,
// each fitting its type), and at most 200 characters of any text. Never throws.
PageContext ReadPageContext(const Json::Value& json, const AssistantCatalogs& mine);

// ---- The system messages ----

// Once, after the person's first words: who they are.
std::string AboutPersonText(const AssistantPerson& person, std::string_view facts);

// Parts of TurnNoticeText: the time at the studio, and the page the person is on.
std::string NowText(int64_t nowUs, std::string_view timeZone);
std::string PageText(const PageContext& page);

inline constexpr size_t kLongestNoticeBytes = 8 * 1024;
inline constexpr int64_t kFewMessagesLeft = 5;

// After the person's words, every turn: the time, the page, the cart, what the
// browser couldn't do, and how many messages are left when that's fewer than
// kFewMessagesLeft. At most kLongestNoticeBytes: past that, whole lines are left
// out, never the time or the messages left. What people typed is quoted, and
// said to be information.
std::string TurnNoticeText(
    int64_t nowUs, std::string_view timeZone, const PageContext& page, int64_t messagesLeft);

// ---- Message contents, as JSON arrays of blocks ----

std::string TextContent(const std::vector<std::string>& texts);

struct ToolResultText {
    std::string toolUseId;
    std::string text;
    bool isError = false;
};

// The results, then `words` in a block of their own (none when empty): what a
// person typed is never part of a tool's result.
std::string UserContent(const std::vector<ToolResultText>& results, std::string_view words);

// assistant_messages rows, in order, as the request's messages, byte for byte.
// Neighbouring user rows become one message: the results that were ready when a
// card was shown, then the card's own.
std::vector<Claude::Message> MessagesFromRows(const KeyValueTableArray& rows);

// The most tokens `text` could plausibly be. The helpdesk's own requests measure
// about 2.75 bytes a token; this counts 2, so it's over rather than under.
int64_t MostTokens(std::string_view text);

// How many tokens this many bytes of a request most likely are, by the same
// measure: for weighing much text at once, where counting over by a third would
// leave out what fits.
int64_t LikelyTokens(size_t bytes);

// How many tokens a request with these rows would have in its prompt, at most:
// what Claude counted for the last answer, that answer, and an estimate of what
// was added since. 0 before the first answer, when nothing has been counted.
// `toolTokens`: what a tool takes that a row since then loads.
int64_t NextPromptTokens(const KeyValueTableArray& rows,
    const std::function<int64_t(const std::string& tool)>& toolTokens = {});

// The names of the tools a message's content calls, in order. Claude's own
// searches for tools aren't among them.
std::vector<std::string> ToolsCalled(std::string_view contentJson);

// A system message's content with the deferred tools `names` loaded from there on
// (Claude::kToolChangesBeta). `contentJson`: what it has so far, "" for nothing.
std::string WithTools(std::string_view contentJson, const std::vector<std::string>& names);

// The names of the tools a message's content loads that way.
std::vector<std::string> ToolsAdded(std::string_view contentJson);

// The tool calls at the end of the conversation that have no result yet.
std::vector<std::string> UnansweredToolUses(const KeyValueTableArray& rows);

}  // namespace Assistant
