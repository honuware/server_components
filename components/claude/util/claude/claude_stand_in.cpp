#include "util/claude/claude_stand_in.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <date/date.h>

#include "util/claude/raw_json.h"
#include "util/clock.h"
#include "util/json_value.h"

namespace Claude {

namespace {

std::string ResponseJson(std::string_view id, std::string_view contentJson,
    std::string_view stopReason, int64_t inputTokens, int64_t outputTokens) {
    return R"({"id":)" + JsonString(id)
        + R"(,"type":"message","role":"assistant","model":"stand-in","content":)"
        + std::string(contentJson) + R"(,"stop_reason":)" + JsonString(stopReason)
        + R"(,"usage":{"input_tokens":)" + std::to_string(inputTokens)
        + R"(,"output_tokens":)" + std::to_string(outputTokens) + "}}";
}

std::string TextBlocks(std::string_view text) {
    return R"([{"type":"text","text":)" + JsonString(text) + "}]";
}

std::string ToolUseBlocks(
    std::string_view id, std::string_view name, std::string_view inputJson) {
    return R"([{"type":"tool_use","id":)" + JsonString(id) + R"(,"name":)" + JsonString(name)
        + R"(,"input":)" + std::string(inputJson) + "}]";
}

// A search for `name` that found it, as the API sends one: the call to Claude's
// own tool, then its result. Without the closing bracket, for a block to follow.
std::string ToolSearchBlocks(std::string_view id, std::string_view name) {
    return R"([{"type":"server_tool_use","id":)" + JsonString(id) + R"(,"name":)"
        + JsonString(kToolSearchToolName) + R"(,"input":{"query":)" + JsonString(name)
        + R"(}},{"type":"tool_search_tool_result","tool_use_id":)" + JsonString(id)
        + R"(,"content":{"type":"tool_search_tool_search_result","tool_references":)"
        + R"([{"type":"tool_reference","tool_name":)" + JsonString(name) + "}]}}";
}

SendResult ReplyFrom(std::string_view responseJson) {
    SendResult result;
    result.response = ParseResponse(responseJson);
    if (!result.response) throw std::invalid_argument("not a Messages API response");
    result.statusCode = 200;
    result.requestId = "stand-in";
    result.attempts = 1;
    return result;
}

}  // namespace

void ScriptedClaude::QueueText(std::string_view text) {
    QueueBlocks(TextBlocks(text), "end_turn");
}

void ScriptedClaude::QueueToolUse(
    std::string_view id, std::string_view name, std::string_view inputJson) {
    QueueBlocks(ToolUseBlocks(id, name, inputJson), "tool_use");
}

void ScriptedClaude::QueueBlocks(std::string_view contentJson, std::string_view stopReason) {
    QueueResponse(ResponseJson("msg_scripted", contentJson, stopReason, 100, 10));
}

void ScriptedClaude::QueueResponse(std::string_view responseJson) {
    SendResult reply = ReplyFrom(responseJson);
    std::lock_guard<std::mutex> lock(mutex_);
    replies_.push(std::move(reply));
}

void ScriptedClaude::QueueFailure(Failure failure, int statusCode) {
    SendResult reply;
    reply.failure = failure;
    reply.statusCode = statusCode;
    reply.error = "a scripted failure";
    reply.attempts = 1;
    std::lock_guard<std::mutex> lock(mutex_);
    replies_.push(std::move(reply));
}

SendResult ScriptedClaude::Send(const MessagesRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    requests_.push_back(request);
    if (replies_.empty()) {
        SendResult result;
        result.failure = Failure::BadResponse;
        result.error = "ScriptedClaude has no reply left";
        return result;
    }
    SendResult reply = std::move(replies_.front());
    replies_.pop();
    return reply;
}

std::vector<MessagesRequest> ScriptedClaude::GetRequests() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
}

size_t ScriptedClaude::RepliesLeft() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return replies_.size();
}

namespace {

// std::regex can run out of stack on very long text.
constexpr size_t kLongestMatchedText = 2000;

struct Step {
    std::string tool;  // empty for the text that ends the turn
    std::string as;    // another name for its result, or empty
    Json::Value input;
    std::string text;
};

struct Rule {
    std::regex when;
    std::vector<Step> steps;
};

// What the conversation holds that a rule can use.
struct Turn {
    std::string words;        // the person's latest
    size_t repliesSince = 0;  // the model's, since those words
    std::map<std::string, std::string> results;  // by tool name, since those words
    std::vector<std::string> resultOfReply;      // each reply's, since those words
    std::optional<std::string> refusal;  // the latest result's, when it was one
    std::vector<std::string> match;      // the rule's pattern and its groups
};

// A placeholder that nothing fills; the message says which.
struct NoValue : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string TextMember(const Json::Value& object, std::string_view key) {
    const Json::Value* child = nullptr;
    if (!object.HasChild(key, &child) || !child->Is<std::string>()) return "";
    return child->Get<std::string>();
}

// A tool_result's content: a string, or text blocks.
std::string ResultText(const Json::Value& block) {
    const Json::Value* content = nullptr;
    if (!block.HasChild("content", &content)) return "";
    if (!content->IsArray()) return content->ToSimpleString();
    std::string text;
    for (const Json::Value& part : content->GetArray()) text += TextMember(part, "text");
    return text;
}

// What a tool said no with: {"refused": code, "message": ...}, or an error. A card
// the person cancelled, {"cancelled": true, "message": ...}, is a no as well.
std::optional<std::string> RefusalIn(const Json::Value& block, const std::string& text) {
    const Json::Value* child = nullptr;
    if (IsJson(text)) {
        const Json::Value json = Json::Value::FromText(text);
        if (json.HasChild("refused", &child)) {
            const std::string message = TextMember(json, "message");
            return message.empty() ? text : message;
        }
        if (json.HasChild("cancelled", &child) && child->Is<bool>() && child->Get<bool>()) {
            const std::string message = TextMember(json, "message");
            if (!message.empty()) return message;
        }
    }
    if (block.HasChild("is_error", &child) && child->Is<bool>() && child->Get<bool>()) return text;
    return std::nullopt;
}

Turn ReadTurn(const MessagesRequest& request) {
    Turn turn;
    std::map<std::string, std::string> toolNames;  // by tool_use id
    for (const Message& message : request.messages) {
        if (message.role == Role::System) continue;
        const Json::Value content = Json::Value::FromText(message.contentJson);
        std::string words;
        std::vector<const Json::Value*> results;
        if (content.Is<std::string>()) {
            words = content.Get<std::string>();
        } else if (content.IsArray()) {
            for (const Json::Value& block : content.GetArray()) {
                const std::string type = TextMember(block, "type");
                if (type == "text") {
                    words += (words.empty() ? "" : "\n") + TextMember(block, "text");
                } else if (type == "tool_use") {
                    toolNames[TextMember(block, "id")] = TextMember(block, "name");
                } else if (type == "tool_result") {
                    results.push_back(&block);
                }
            }
        }
        if (message.role == Role::Assistant) {
            ++turn.repliesSince;
        } else if (!words.empty()) {
            // New words start a new turn; results beside them belong to the last.
            turn = Turn{};
            turn.words = words;
        } else {
            turn.refusal.reset();
            for (const Json::Value* block : results) {
                const std::string text = ResultText(*block);
                turn.results[toolNames[TextMember(*block, "tool_use_id")]] = text;
                turn.resultOfReply.resize(turn.repliesSince);
                if (!turn.resultOfReply.empty()) turn.resultOfReply.back() = text;
                if (!turn.refusal) turn.refusal = RefusalIn(*block, text);
            }
        }
    }
    return turn;
}

// Whether the request sends `tool` deferred, for Claude to search for.
bool IsDeferred(const MessagesRequest& request, const std::string& tool) {
    if (request.toolsJson.empty()) return false;
    // Kept while its array is read.
    const Json::Value tools = Json::Value::FromText(request.toolsJson);
    for (const Json::Value& one : tools.GetArray()) {
        const Json::Value* deferred = nullptr;
        if (TextMember(one, "name") == tool && one.HasChild("defer_loading", &deferred)) {
            return deferred->Is<bool>() && deferred->Get<bool>();
        }
    }
    return false;
}

// Whether a system message's content loads `tool`.
bool Adds(const std::string& contentJson, const std::string& tool) {
    // Kept while its array is read.
    const Json::Value content = Json::Value::FromText(contentJson);
    if (!content.IsArray()) return false;
    for (const Json::Value& block : content.GetArray()) {
        const Json::Value* added = nullptr;
        if (TextMember(block, "type") == "tool_addition" && block.HasChild("tool", &added)
            && TextMember(*added, "name") == tool) {
            return true;
        }
    }
    return false;
}

// Whether a search earlier in the conversation found `tool`, or a system message
// loaded it: the API keeps it loaded from there on.
bool WasFound(const MessagesRequest& request, const std::string& tool) {
    for (const Message& message : request.messages) {
        if (message.role == Role::System && Adds(message.contentJson, tool)) return true;
        if (message.role != Role::Assistant) continue;
        const std::optional<Response> reply =
            ParseResponse(R"({"type":"message","content":)" + message.contentJson + "}");
        if (!reply) continue;
        if (std::find(reply->toolsFound.begin(), reply->toolsFound.end(), tool)
            != reply->toolsFound.end()) {
            return true;
        }
    }
    return false;
}

std::string DateFor(const std::string& name) {
    static constexpr std::array<const char*, 7> kWeekdays = {
        "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
    const date::sys_days today = date::floor<date::days>(
        date::sys_time<std::chrono::microseconds>(std::chrono::microseconds(Util::NowUs())));
    if (name == "today") return date::format("%F", today);
    if (name == "tomorrow") return date::format("%F", today + date::days(1));
    for (unsigned day = 0; day < kWeekdays.size(); ++day) {
        if (name != kWeekdays[day]) continue;
        const date::days ahead = date::weekday(day) - date::weekday(today);
        return date::format("%F", today + (ahead == date::days(0) ? date::days(7) : ahead));
    }
    throw NoValue("date." + name);
}

// An index into a list of `size`; `size` itself when `text` isn't one.
size_t IndexFrom(const std::string& text, size_t size) {
    if (text.empty() || text.size() > 4
        || text.find_first_not_of("0123456789") != std::string::npos) {
        return size;
    }
    return std::min(static_cast<size_t>(std::stoul(text)), size);
}

Json::Value ValueOf(const std::string& placeholder, const Turn& turn) {
    std::vector<std::string> path;
    std::istringstream parts(placeholder);
    for (std::string part; std::getline(parts, part, '.');) path.push_back(part);
    if (path.empty()) throw NoValue(placeholder);

    if (path[0] == "text" && path.size() > 1) {
        return Json::Value(ValueOf(placeholder.substr(5), turn).ToSimpleString());
    }
    if (path[0] == "date" && path.size() == 2) return Json::Value(DateFor(path[1]));
    if (path[0] == "match" && path.size() == 2) {
        const size_t group = IndexFrom(path[1], turn.match.size());
        if (group == turn.match.size() || turn.match[group].empty()) throw NoValue(placeholder);
        return Json::Value(turn.match[group]);
    }
    const auto result = turn.results.find(path[0]);
    if (result == turn.results.end()) throw NoValue(placeholder);
    if (!IsJson(result->second)) {
        if (path.size() > 1) throw NoValue(placeholder);
        return Json::Value(result->second);
    }
    Json::Value value = Json::Value::FromText(result->second);
    for (size_t i = 1; i < path.size(); ++i) {
        const Json::Value* next = nullptr;
        if (value.IsArray()) {
            const size_t index = IndexFrom(path[i], value.GetArray().size());
            if (index < value.GetArray().size()) next = &std::as_const(value).GetArray()[index];
        } else {
            std::as_const(value).HasChild(path[i], &next);
        }
        if (next == nullptr) throw NoValue(placeholder);
        Json::Value child = *next;
        value = std::move(child);
    }
    return value;
}

// The value of the first of a placeholder's alternatives, "a.b|a.c", that has one.
Json::Value FirstValueOf(const std::string& placeholder, const Turn& turn) {
    std::istringstream alternatives(placeholder);
    for (std::string one; std::getline(alternatives, one, '|');) {
        try {
            return ValueOf(one, turn);
        } catch (const NoValue&) {
            // The next one may have it.
        }
    }
    throw NoValue(placeholder);
}

// `text` with each {{...}} filled in; the value itself, with its type, when the
// text is nothing but one placeholder.
Json::Value Fill(const std::string& text, const Turn& turn) {
    std::string filled;
    size_t at = 0;
    while (true) {
        const size_t open = text.find("{{", at);
        const size_t close = open == std::string::npos ? open : text.find("}}", open);
        if (close == std::string::npos) return Json::Value(filled + text.substr(at));
        const Json::Value value = FirstValueOf(text.substr(open + 2, close - open - 2), turn);
        if (open == 0 && close + 2 == text.size()) return value;
        filled += text.substr(at, open - at) + value.ToSimpleString();
        at = close + 2;
    }
}

Json::Value FillAll(const Json::Value& value, const Turn& turn) {
    if (value.Is<std::string>()) return Fill(value.Get<std::string>(), turn);
    if (value.IsArray()) {
        Json::JsonArray filled;
        for (const Json::Value& element : value.GetArray()) {
            filled.push_back(FillAll(element, turn));
        }
        return Json::Value(std::move(filled));
    }
    if (value.HasChildren()) {
        Json::JsonObject filled;
        for (const auto& [name, child] : value.GetChildren()) {
            filled[name] = FillAll(child, turn);
        }
        return Json::Value(std::move(filled));
    }
    return value;
}

// The tools a rule uses, one a line.
std::string ToolNames(const Rule& rule) {
    std::string names;
    for (const Step& step : rule.steps) {
        if (!step.tool.empty()) names += (names.empty() ? "" : "\n") + step.tool;
    }
    return names;
}

void AllowOnly(const Json::Value& object, const std::vector<std::string>& names,
    const std::string& where) {
    if (!object.HasChildren()) throw std::runtime_error(where + " isn't a JSON object");
    for (const auto& [name, child] : object.GetChildren()) {
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            throw std::runtime_error(where + " has an unknown field '" + name + "'");
        }
    }
}

Rule ReadRule(const Json::Value& json, const std::string& where) {
    AllowOnly(json, {"when", "steps"}, where);
    Rule rule;
    const std::string when = TextMember(json, "when");
    if (when.empty()) throw std::runtime_error(where + " has no 'when'");
    try {
        rule.when = std::regex(when, std::regex::ECMAScript | std::regex::icase);
    } catch (const std::regex_error& error) {
        throw std::runtime_error(where + " has a 'when' that isn't a pattern: " + error.what());
    }
    const Json::Value* steps = nullptr;
    if (!json.HasChild("steps", &steps) || !steps->IsArray() || steps->GetArray().empty()) {
        throw std::runtime_error(where + " has no 'steps'");
    }
    for (const Json::Value& stepJson : steps->GetArray()) {
        AllowOnly(stepJson, {"tool", "input", "as", "text"}, where + ", in a step,");
        Step step;
        step.tool = TextMember(stepJson, "tool");
        step.text = TextMember(stepJson, "text");
        const Json::Value* as = nullptr;
        if (stepJson.HasChild("as", &as)) {
            step.as = TextMember(stepJson, "as");
            if (step.tool.empty() || step.as.empty() || step.as.find('.') != std::string::npos
                || step.as == "date" || step.as == "match" || step.as == "text") {
                throw std::runtime_error(where + " has an 'as' that can't name a tool's result");
            }
        }
        step.input = Json::Value(Json::JsonObject{});
        const Json::Value* input = nullptr;
        if (stepJson.HasChild("input", &input)) step.input = *input;
        const bool last = rule.steps.size() + 1 == steps->GetArray().size();
        const bool good = last ? step.tool.empty() && !step.text.empty()
                               : !step.tool.empty() && step.text.empty()
                                     && step.input.HasChildren();
        if (!good) {
            throw std::runtime_error(
                where + " must be tool steps, each with an input object, then one text");
        }
        rule.steps.push_back(std::move(step));
    }
    return rule;
}

}  // namespace

struct RulesClaude::Rules {
    std::vector<Rule> rules;
    std::string otherwise;
};

RulesClaude::RulesClaude(std::string_view rulesJson) {
    if (!IsJson(rulesJson)) throw std::runtime_error("the stand-in's rules aren't JSON");
    const Json::Value json = Json::Value::FromText(rulesJson);
    AllowOnly(json, {"rules", "otherwise"}, "the stand-in's rules file");
    auto rules = std::make_unique<Rules>();
    rules->otherwise = TextMember(json, "otherwise");
    if (rules->otherwise.empty()) {
        throw std::runtime_error("the stand-in's rules file has no 'otherwise' text");
    }
    const Json::Value* list = nullptr;
    if (!json.HasChild("rules", &list) || !list->IsArray()) {
        throw std::runtime_error("the stand-in's rules file has no 'rules' list");
    }
    for (const Json::Value& rule : list->GetArray()) {
        rules->rules.push_back(
            ReadRule(rule, "the stand-in's rule " + std::to_string(rules->rules.size() + 1)));
    }
    rules_ = std::move(rules);
}

RulesClaude::~RulesClaude() = default;

SendResult RulesClaude::Send(const MessagesRequest& request) {
    try {
        // Building what the real client would send refuses a request the API
        // couldn't take, and its size makes a believable token count.
        const int64_t inputTokens =
            static_cast<int64_t>(BuildRequestBody(request, "stand-in").size() / 4);
        // Unique in the conversation, and the same every run.
        const std::string number = std::to_string(request.messages.size());
        const auto reply = [&](const std::string& contentJson, const char* stopReason) {
            return ReplyFrom(ResponseJson("msg_standin_" + number, contentJson, stopReason,
                inputTokens, static_cast<int64_t>(contentJson.size() / 4)));
        };
        const auto say = [&](const std::string& text) {
            return reply(TextBlocks(text), "end_turn");
        };

        Turn turn = ReadTurn(request);
        if (turn.refusal) return say(*turn.refusal);
        const std::string words = turn.words.substr(0, kLongestMatchedText);
        for (const Rule& rule : rules_->rules) {
            std::smatch match;
            if (!std::regex_search(words, match, rule.when)) continue;
            for (const auto& group : match) turn.match.push_back(group.str());
            for (size_t i = 0; i < std::min(turn.resultOfReply.size(), rule.steps.size()); ++i) {
                if (!rule.steps[i].as.empty()) turn.results[rule.steps[i].as] = turn.resultOfReply[i];
            }
            const Step& step = rule.steps[std::min(turn.repliesSince, rule.steps.size() - 1)];
            try {
                if (step.tool.empty()) return say(Fill(step.text, turn).ToSimpleString());
                if (request.toolsJson.empty() && !request.system.empty()) return say(ToolNames(rule));
                const std::string call = ToolUseBlocks("toolu_standin_" + number, step.tool,
                    FillAll(step.input, turn).ToString());
                if (IsDeferred(request, step.tool) && !WasFound(request, step.tool)) {
                    return reply(ToolSearchBlocks("srvtoolu_standin_" + number, step.tool) + ","
                            + call.substr(1),
                        "tool_use");
                }
                return reply(call, "tool_use");
            } catch (const NoValue& missing) {
                return say(std::string("The stand-in model found no value for ")
                    + missing.what() + ".");
            }
        }
        return say(rules_->otherwise);
    } catch (const std::exception& error) {
        SendResult result;
        result.failure = Failure::InvalidRequest;
        result.error = error.what();
        return result;
    }
}

std::string_view BuiltInRules() {
    // One rule per question of the walkthrough. The application that registers the
    // tools owns their fields: these are the inputs its schemas take, every one of
    // them, and the results it answers with. page_open is the engine's own.
    static constexpr std::string_view kRules = R"json({
"rules": [
  {"when": "massage.*\\b(and|plus|with)\\b.*\\bspa\\b",
   "steps": [
     {"tool": "services_find", "as": "massage", "input": {"text": "massage", "provider": ""}},
     {"tool": "services_find_openings", "as": "massage_times", "input": {
       "product_id": "{{massage.services.0.product_id}}",
       "variant_id": 0, "provider_person_id": 0, "facility_id": 0,
       "from_date": "{{date.tuesday}}", "to_date": "{{date.tuesday}}",
       "days": [], "time_of_day": "any"}},
     {"tool": "services_find", "as": "spa", "input": {"text": "spa", "provider": ""}},
     {"tool": "services_find_openings", "as": "spa_times", "input": {
       "product_id": "{{spa.services.0.product_id}}",
       "variant_id": 0, "provider_person_id": 0, "facility_id": 0,
       "from_date": "{{date.wednesday}}", "to_date": "{{date.wednesday}}",
       "days": [], "time_of_day": "any"}},
     {"tool": "cart_add_items", "input": {"items": [
       {"type": "service",
        "id": "{{massage.services.0.product_id}}",
        "variant_id": "{{massage_times.openings.0.lengths.0.variant_id}}",
        "date": "{{massage_times.openings.0.date}}",
        "time": "{{massage_times.openings.0.time}}",
        "provider_person_id": "{{massage_times.openings.0.provider_person_id}}",
        "facility_id": "{{massage_times.openings.0.facility_id}}",
        "quantity": 1},
       {"type": "service",
        "id": "{{spa.services.0.product_id}}",
        "variant_id": "{{spa_times.openings.0.lengths.0.variant_id}}",
        "date": "{{spa_times.openings.0.date}}",
        "time": "{{spa_times.openings.0.time}}",
        "provider_person_id": 0,
        "facility_id": "{{spa_times.openings.0.facility_id}}",
        "quantity": 1}]}},
     {"text": "I've put {{massage.services.0.name}} and {{spa.services.0.name}} in your cart. Nothing is booked until you pay."}]},
  {"when": "\\b(openings?|open|free|available)\\b.*massage|massage.*\\b(openings?|open|free|available)\\b",
   "steps": [
     {"tool": "services_find", "input": {"text": "massage", "provider": ""}},
     {"tool": "services_find_openings", "input": {
       "product_id": "{{services_find.services.0.product_id}}",
       "variant_id": 0, "provider_person_id": 0, "facility_id": 0,
       "from_date": "{{date.tuesday}}", "to_date": "{{date.tuesday}}",
       "days": [], "time_of_day": "afternoon"}},
     {"tool": "page_open", "input": {
       "route": "service_booking",
       "params": [
         {"name": "productId", "value": "{{text.services_find.services.0.product_id}}"},
         {"name": "provider", "value": "{{text.services_find_openings.openings.0.provider_person_id}}"},
         {"name": "date", "value": "{{services_find_openings.openings.0.date}}"}]}},
     {"text": "Here are Tuesday's openings for {{services_find.services.0.name}} with {{services_find_openings.openings.0.provider}}. Pick a time on this page."}]},
  {"when": "\\b(can|won).{0,3}t make\\b|\\bskip\\b",
   "steps": [
     {"tool": "account_get_weekly_plan", "input": {}},
     {"tool": "plan_update", "input": {
       "action": "not_going",
       "class_schedule_slot_id": "{{account_get_weekly_plan.next_four_weeks.dates.0.class_schedule_slot_id}}",
       "date": "{{account_get_weekly_plan.next_four_weeks.dates.0.date}}",
       "note": "", "with_linked_classes": false}},
     {"text": "{{account_get_weekly_plan.next_four_weeks.dates.0.class_name}} on {{account_get_weekly_plan.next_four_weeks.dates.0.when}}: {{plan_update.done|plan_update.already|plan_update.question}}"}]},
  {"when": "\\bcancel\\b.*\\b(booking|appointment|massage|class)\\b",
   "steps": [
     {"tool": "account_find_bookings", "input": {
       "status": "upcoming", "type": "any", "booking_id": 0}},
     {"tool": "page_open", "input": {
       "route": "my_bookings",
       "params": [
         {"name": "booking", "value": "{{text.account_find_bookings.bookings.0.booking_id}}"}]}},
     {"text": "Here's {{account_find_bookings.bookings.0.name}}. The page shows what you'd get back. Press Cancel there if you want to go ahead."}]},
  {"when": "\\b(add|plan|put)\\b.*\\b(class|plan|week|every)\\b",
   "steps": [
     {"tool": "schedule_find_times", "input": {
       "class_id": 0, "instructor": "", "facility_id": 0, "kinds": ["class"],
       "only_mine": false, "only_bookable": true,
       "from_date": "{{date.tomorrow}}", "to_date": "{{date.tuesday}}",
       "days": [], "time_of_day": "any"}},
     {"tool": "plan_update", "input": {
       "action": "add_weekly",
       "class_schedule_slot_id": "{{schedule_find_times.times.0.class_schedule_slot_id}}",
       "date": "", "note": "", "with_linked_classes": false}},
     {"text": "{{schedule_find_times.times.0.name}}: {{plan_update.done|plan_update.already|plan_update.question}}"}]}
],
"otherwise": "I can only help with this website and what you can do on it."
})json";
    return kRules;
}

ClaudeClientPtr MakeStandInFromSetting(const std::string& setting) {
    if (setting == "rules") return std::make_shared<RulesClaude>(BuiltInRules());
    std::ifstream file(setting, std::ios::in | std::ios::binary);
    std::ostringstream text;
    if (!file.is_open() || !(text << file.rdbuf())) {
        throw std::runtime_error("HONUWARE_ASSISTANT_STAND_IN must be rules, or the path of a "
                                 "file of rules. Can't read '" + setting + "'");
    }
    try {
        return std::make_shared<RulesClaude>(text.str());
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(
            "HONUWARE_ASSISTANT_STAND_IN: in '" + setting + "', " + error.what());
    }
}

}  // namespace Claude
