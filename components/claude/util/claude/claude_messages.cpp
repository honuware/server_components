#include "util/claude/claude_messages.h"

#include <algorithm>
#include <stdexcept>

#include "util/claude/raw_json.h"
#include "util/json_value.h"

namespace Claude {

namespace {

const char* EffortText(Effort effort) {
    switch (effort) {
    case Effort::Low: return "low";
    case Effort::Medium: return "medium";
    case Effort::High: return "high";
    }
    return "low";
}

const char* RoleText(Role role) {
    switch (role) {
    case Role::User: return "user";
    case Role::Assistant: return "assistant";
    case Role::System: return "system";
    }
    return "user";
}

const char* CacheControl(CacheLifetime lifetime) {
    return lifetime == CacheLifetime::OneHour ? R"({"type":"ephemeral","ttl":"1h"})"
                                              : R"({"type":"ephemeral","ttl":"5m"})";
}

StopReason StopReasonFrom(std::string_view text) {
    if (text == "end_turn") return StopReason::EndTurn;
    if (text == "tool_use") return StopReason::ToolUse;
    if (text == "max_tokens") return StopReason::MaxTokens;
    if (text == "stop_sequence") return StopReason::StopSequence;
    if (text == "pause_turn") return StopReason::PauseTurn;
    if (text == "refusal") return StopReason::Refusal;
    return StopReason::Other;
}

// The string member `key`, or "" when it's missing, null or something else.
std::string StringMember(std::string_view object, std::string_view key) {
    const std::optional<std::string_view> raw = RawMember(object, key);
    return raw ? StringFromJson(*raw).value_or("") : "";
}

// The count member `key`; 0 when it's missing, null, negative or not a number.
int64_t CountMember(std::string_view object, std::string_view key) {
    const std::optional<std::string_view> raw = RawMember(object, key);
    if (!raw) return 0;
    const Json::Value value = Json::Value::FromText(*raw);
    return value.Is<int64_t>() ? std::max<int64_t>(value.Get<int64_t>(), 0) : 0;
}

Usage UsageFrom(std::string_view json) {
    Usage usage;
    usage.inputTokens = CountMember(json, "input_tokens");
    usage.outputTokens = CountMember(json, "output_tokens");
    usage.cacheReadTokens = CountMember(json, "cache_read_input_tokens");
    if (const auto byLifetime = RawMember(json, "cache_creation")) {
        usage.cacheWrite5mTokens = CountMember(*byLifetime, "ephemeral_5m_input_tokens");
        usage.cacheWrite1hTokens = CountMember(*byLifetime, "ephemeral_1h_input_tokens");
    }
    // Writes the breakdown doesn't explain count at the dearer rate, so a budget
    // is never told less than was spent.
    const int64_t written = CountMember(json, "cache_creation_input_tokens");
    usage.cacheWrite1hTokens +=
        std::max<int64_t>(written - usage.cacheWrite5mTokens - usage.cacheWrite1hTokens, 0);
    return usage;
}

void RequireJson(const std::string& text, std::string_view firstCharacters, const char* what) {
    if (text.empty() || firstCharacters.find(text[0]) == std::string_view::npos || !IsJson(text)) {
        throw std::invalid_argument(what);
    }
}

// Thinking and empty text take no cache breakpoint.
bool TakesCacheControl(std::string_view block) {
    const std::string type = StringMember(block, "type");
    return type == "text" ? !StringMember(block, "text").empty()
                          : type == "tool_use" || type == "tool_result";
}

// `contentJson` with a cache breakpoint on its last block that takes one, and
// every other byte as it was. std::nullopt when none does.
std::optional<std::string> WithCacheControl(const std::string& contentJson) {
    const std::string mark =
        std::string(R"(,"cache_control":)") + CacheControl(CacheLifetime::FiveMinutes);
    if (const std::optional<std::string> words = StringFromJson(contentJson)) {
        if (words->empty()) return std::nullopt;
        return R"([{"type":"text","text":)" + contentJson + mark + "}]";
    }
    const auto blocks = RawElements(contentJson);
    if (!blocks) return std::nullopt;
    for (auto block = blocks->rbegin(); block != blocks->rend(); ++block) {
        if (!TakesCacheControl(*block)) continue;
        std::string marked = contentJson;
        // Before the block's closing brace.
        const auto end = static_cast<size_t>(block->data() - contentJson.data()) + block->size();
        marked.insert(end - 1, mark);
        return marked;
    }
    return std::nullopt;
}

}  // namespace

std::string BuildRequestBody(const MessagesRequest& request, std::string_view model,
    ProfilePlace profilePlace, CachePlace cachePlace) {
    std::string body = R"({"model":)" + JsonString(model)
        + R"(,"max_tokens":)" + std::to_string(request.maxTokens)
        + R"(,"output_config":{"effort":")" + EffortText(request.effort)
        + R"("},"thinking":{"type":")" + (request.thinking ? "adaptive" : "disabled") + R"("})";
    if (profilePlace == ProfilePlace::Body && !request.userProfileId.empty()) {
        body += R"(,"user_profile_id":)" + JsonString(request.userProfileId);
    }
    if (!request.userId.empty()) {
        body += R"(,"metadata":{"user_id":)" + JsonString(request.userId) + '}';
    }
    if (request.cacheConversation && cachePlace == CachePlace::TopLevel) {
        body += R"(,"cache_control":)";
        body += CacheControl(CacheLifetime::FiveMinutes);
    }
    if (!request.toolsJson.empty()) {
        RequireJson(request.toolsJson, "[", "the tools aren't a JSON array");
        body += request.toolChoice == ToolChoice::None ? R"(,"tool_choice":{"type":"none"})"
                                                       : R"(,"tool_choice":{"type":"auto"})";
        body += R"(,"tools":)" + request.toolsJson;
    }
    if (!request.system.empty()) {
        body += R"(,"system":[)";
        for (size_t i = 0; i < request.system.size(); ++i) {
            const SystemBlock& block = request.system[i];
            if (i > 0) body += ',';
            body += R"({"type":"text","text":)" + JsonString(block.text);
            if (block.cache != CacheLifetime::None) {
                body += R"(,"cache_control":)";
                body += CacheControl(block.cache);
            }
            body += '}';
        }
        body += ']';
    }
    if (request.messages.empty()) {
        throw std::invalid_argument("there are no messages");
    }
    for (const Message& message : request.messages) {
        RequireJson(message.contentJson, "[\"", "a message's content isn't a JSON array or string");
    }
    size_t markedAt = request.messages.size();
    std::optional<std::string> marked;
    if (request.cacheConversation && cachePlace == CachePlace::LastBlock) {
        while (!marked && markedAt > 0) marked = WithCacheControl(request.messages[--markedAt].contentJson);
    }
    body += R"(,"messages":[)";
    for (size_t i = 0; i < request.messages.size(); ++i) {
        const Message& message = request.messages[i];
        if (i > 0) body += ',';
        body += R"({"role":")";
        body += RoleText(message.role);
        body += R"(","content":)" + (marked && i == markedAt ? *marked : message.contentJson) + '}';
    }
    body += "]}";
    return body;
}

std::optional<Response> ParseResponse(std::string_view body) {
    if (!IsJson(body)) return std::nullopt;
    const std::optional<std::string_view> content = RawMember(body, "content");
    if (!content || StringMember(body, "type") != "message") return std::nullopt;
    const std::optional<std::vector<std::string_view>> blocks = RawElements(*content);
    if (!blocks) return std::nullopt;

    Response response;
    response.id = StringMember(body, "id");
    response.model = StringMember(body, "model");
    response.contentJson = std::string(*content);
    for (std::string_view raw : *blocks) {
        ContentBlock block;
        block.type = StringMember(raw, "type");
        block.rawJson = std::string(raw);
        if (block.type == "text") {
            const std::string text = StringMember(raw, "text");
            if (!response.text.empty() && !text.empty()) response.text += "\n\n";
            response.text += text;
        } else if (block.type == "tool_use") {
            ToolCall call;
            call.id = StringMember(raw, "id");
            call.name = StringMember(raw, "name");
            call.inputJson = std::string(RawMember(raw, "input").value_or("{}"));
            if (call.id.empty() || call.name.empty()) return std::nullopt;
            response.toolCalls.push_back(std::move(call));
        } else if (block.type == "server_tool_use") {
            if (StringMember(raw, "name") == kToolSearchToolName) ++response.toolSearches;
        } else if (block.type == "tool_search_tool_result") {
            // An error (tool_search_tool_result_error) has no references.
            const auto result = RawMember(raw, "content");
            const auto references = result ? RawMember(*result, "tool_references") : std::nullopt;
            const auto found = references ? RawElements(*references) : std::nullopt;
            for (std::string_view reference : found.value_or(std::vector<std::string_view>{})) {
                const std::string name = StringMember(reference, "tool_name");
                if (!name.empty()) response.toolsFound.push_back(name);
            }
        }
        response.blocks.push_back(std::move(block));
    }
    response.stopReasonText = StringMember(body, "stop_reason");
    response.stopReason = StopReasonFrom(response.stopReasonText);
    if (const auto details = RawMember(body, "stop_details")) {
        response.refusalCategory = StringMember(*details, "category");
        response.refusalExplanation = StringMember(*details, "explanation");
    }
    if (const auto usage = RawMember(body, "usage")) {
        response.usage = UsageFrom(*usage);
    }
    return response;
}

}  // namespace Claude
