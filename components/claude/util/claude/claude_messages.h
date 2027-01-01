#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Claude {

// The Claude Messages API's request and response, as far as the assistant uses
// them. https://platform.claude.com/docs/en/api/messages

// How long a prompt prefix stays in Claude's cache after it's last used.
enum class CacheLifetime { None, FiveMinutes, OneHour };

enum class Role { User, Assistant, System };

struct SystemBlock {
    std::string text;
    // Anything but None puts a cache breakpoint after this block: the tools and
    // every system block up to here are cached together. A longer lifetime must
    // come before a shorter one.
    CacheLifetime cache = CacheLifetime::None;
};

struct Message {
    Role role = Role::User;
    // The message's `content`, as JSON text: an array of blocks, or a string. It
    // goes into the request byte for byte. For an assistant message, exactly the
    // Response::contentJson it came from: Claude checks that its thinking blocks
    // come back unchanged.
    std::string contentJson;
};

enum class Effort { Low, Medium, High };

// Claude's own tool that finds the tools a request sends with "defer_loading":
// true, so that a large set isn't all read before the first word. The search runs
// on Claude's side and comes back in the answer as a server_tool_use block and a
// tool_search_tool_result block, which go back unchanged in the next request.
// https://platform.claude.com/docs/en/agents-and-tools/tool-use/tool-search-tool
inline constexpr const char* kToolSearchToolName = "tool_search_tool_bm25";
inline constexpr const char* kToolSearchToolType = "tool_search_tool_bm25_20251119";

enum class ToolChoice {
    Auto,  // Claude decides
    None,  // no tool calls this time; the tools stay in the cached prefix
};

// Lets a system message of the conversation load a tool that the request defers,
// with a block {"type":"tool_addition","tool":{"type":"tool_reference","name":...}}:
// the request's `tools`, and so its cache and its thinking, stay as they were.
// https://platform.claude.com/docs/en/build-with-claude/mid-conversation-system-messages
inline constexpr const char* kToolChangesBeta = "mid-conversation-tool-changes-2026-07-01";

struct MessagesRequest {
    int maxTokens = 2048;  // thinking counts toward it
    Effort effort = Effort::Low;
    bool thinking = true;
    ToolChoice toolChoice = ToolChoice::Auto;
    // The whole `tools` array as JSON text, byte for byte. Empty for no tools.
    std::string toolsJson;
    std::vector<SystemBlock> system;
    std::vector<Message> messages;
    // Caches the conversation up to its last message for five minutes. CachePlace
    // says who places the breakpoint; the stored messages stay as they are.
    bool cacheConversation = false;
    // Sends kToolChangesBeta, which a conversation with a tool_addition needs. Only
    // for a client that OffersToolChanges.
    bool toolChanges = false;
    // The end customer the request is for: the ID of their Anthropic user
    // profile, so a restriction can fall on them alone. Empty sends none.
    std::string userProfileId;
    // Who asked, as `metadata.user_id`: an opaque ID, never a name or an email.
    // Empty sends none.
    std::string userId;
    // When whoever asked stops waiting. No attempt outlives it.
    std::optional<std::chrono::steady_clock::time_point> deadline;
};

// The request's JSON body, built as text. Throws std::invalid_argument when a
// stored piece isn't the JSON it should be, so a damaged row can't change what
// the rest of the request says.
//
// The user profile goes in the body only on Amazon Bedrock; the other services
// read kUserProfileHeader, and only that, so ask for it where it's read.
// https://platform.claude.com/docs/en/manage-claude/user-profiles/platforms
enum class ProfilePlace { Header, Body };
inline constexpr const char* kUserProfileHeader = "anthropic-user-profile-id";
// How cacheConversation goes out. With TopLevel the API places the breakpoint
// itself. Amazon Bedrock's bedrock-runtime answers 400 to that field, so there it
// goes on the last block that takes one, as the API would have chosen.
// https://platform.claude.com/docs/en/build-with-claude/prompt-caching
enum class CachePlace { TopLevel, LastBlock };
std::string BuildRequestBody(const MessagesRequest& request, std::string_view model,
    ProfilePlace profilePlace = ProfilePlace::Header,
    CachePlace cachePlace = CachePlace::TopLevel);

struct Usage {
    int64_t inputTokens = 0;  // read at the full price: neither from nor to the cache
    int64_t outputTokens = 0;
    int64_t cacheReadTokens = 0;
    int64_t cacheWrite5mTokens = 0;
    int64_t cacheWrite1hTokens = 0;

    // Everything in the prompt, cached or not: what the 100,000-token price step
    // and a conversation's length limit count.
    int64_t PromptTokens() const {
        return inputTokens + cacheReadTokens + cacheWrite5mTokens + cacheWrite1hTokens;
    }
};

enum class StopReason {
    EndTurn,
    ToolUse,
    MaxTokens,
    StopSequence,
    PauseTurn,
    Refusal,
    Other,  // one this code doesn't know; stopReasonText has it
};

struct ContentBlock {
    std::string type;  // "text", "thinking", "tool_use", ...
    std::string rawJson;  // the block exactly as it came
};

struct ToolCall {
    std::string id;
    std::string name;
    std::string inputJson;  // a JSON object, as it came
};

struct Response {
    std::string id;
    std::string model;
    // The `content` array exactly as it came: store this, and send it back as the
    // assistant message's contentJson.
    std::string contentJson;
    std::vector<ContentBlock> blocks;
    // The text blocks, a blank line between them.
    std::string text;
    // Run these only when stopReason is ToolUse: at any other stop one may be cut
    // short.
    std::vector<ToolCall> toolCalls;
    // Claude's own searches for deferred tools in this answer, and the tools they
    // found, in order. Nothing to run or to answer: they are already in
    // contentJson, results and all.
    int toolSearches = 0;
    std::vector<std::string> toolsFound;
    StopReason stopReason = StopReason::Other;
    std::string stopReasonText;
    // Only with StopReason::Refusal, and either may still be empty.
    std::string refusalCategory;
    std::string refusalExplanation;
    Usage usage;
};

// std::nullopt when `body` isn't a Messages API response.
std::optional<Response> ParseResponse(std::string_view body);

}  // namespace Claude
