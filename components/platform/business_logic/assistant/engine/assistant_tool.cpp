#include "business_logic/assistant/engine/assistant_tool.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "util/aws/aws_signature.h"
#include "util/claude/claude_messages.h"

namespace Assistant {

namespace {

const Json::Value* Member(const Json::Value& object, std::string_view key) {
    const Json::Value* found = nullptr;
    return object.HasChild(key, &found) ? found : nullptr;
}

bool IsOfType(const Json::Value& value, const std::string& type) {
    if (type == "string") return value.Is<std::string>();
    if (type == "integer") return value.Is<int64_t>();
    if (type == "number") return value.Is<int64_t>() || value.Is<double>();
    if (type == "boolean") return value.Is<bool>();
    if (type == "array") return value.IsArray();
    if (type == "object") return value.HasChildren();
    if (type == "null") return value.IsNull();
    return false;
}

std::string ProblemAt(const Json::Value& schema, const Json::Value& value, const std::string& where) {
    if (const Json::Value* type = Member(schema, "type")) {
        bool matches = false;
        if (type->IsArray()) {
            for (const Json::Value& one : type->GetArray()) {
                matches = matches || IsOfType(value, one.Get<std::string>());
            }
        } else {
            matches = IsOfType(value, type->Get<std::string>());
        }
        if (!matches) return where + " has the wrong type";
    }
    if (const Json::Value* allowed = Member(schema, "enum")) {
        const Json::JsonArray& values = allowed->GetArray();
        if (std::find(values.begin(), values.end(), value) == values.end()) {
            return where + " isn't one of the allowed values";
        }
    }
    if (value.IsArray()) {
        if (const Json::Value* items = Member(schema, "items")) {
            for (size_t i = 0; i < value.GetArray().size(); ++i) {
                const std::string problem =
                    ProblemAt(*items, value.GetArray()[i], where + "[" + std::to_string(i) + "]");
                if (!problem.empty()) return problem;
            }
        }
    }
    if (value.HasChildren()) {
        if (const Json::Value* required = Member(schema, "required")) {
            for (const Json::Value& name : required->GetArray()) {
                if (Member(value, name.Get<std::string>()) == nullptr) {
                    return where + " has no " + name.Get<std::string>();
                }
            }
        }
        const Json::Value* properties = Member(schema, "properties");
        for (const auto& [name, child] : value.GetChildren()) {
            const Json::Value* property = properties ? Member(*properties, name) : nullptr;
            if (property == nullptr) return where + " has a field it doesn't take";
            const std::string problem = ProblemAt(*property, child, where + "." + name);
            if (!problem.empty()) return problem;
        }
    }
    return "";
}

// Whether every object in the schema refuses fields it doesn't list.
bool IsClosed(const Json::Value& schema) {
    if (const Json::Value* properties = Member(schema, "properties")) {
        const Json::Value* extra = Member(schema, "additionalProperties");
        if (extra == nullptr || !extra->Is<bool>() || extra->Get<bool>()) return false;
        for (const auto& [name, child] : properties->GetChildren()) {
            if (!IsClosed(child)) return false;
        }
    }
    const Json::Value* items = Member(schema, "items");
    return items == nullptr || IsClosed(*items);
}

void Require(const AssistantTool& tool, bool good, const char* what) {
    if (!good) throw std::logic_error("assistant tool '" + tool.name + "' " + what);
}

}  // namespace

ToolOutcome ToolOutcome::Result(Json::Value content) {
    ToolOutcome outcome;
    outcome.content = std::move(content);
    return outcome;
}

ToolOutcome ToolOutcome::BrowserAction(Json::Value action, Json::Value content) {
    ToolOutcome outcome;
    outcome.kind = Kind::BrowserAction;
    outcome.action = std::move(action);
    outcome.content = std::move(content);
    return outcome;
}

ToolOutcome ToolOutcome::PendingConfirm(Json::Value card) {
    ToolOutcome outcome;
    outcome.kind = Kind::PendingConfirm;
    outcome.card = std::move(card);
    return outcome;
}

ToolOutcome ToolOutcome::Refused(
    std::string_view code, std::string_view message, std::string_view fix) {
    ToolOutcome outcome;
    outcome.kind = Kind::Refused;
    Json::JsonObject content{
        {"refused", Json::Value(code)}, {"message", Json::Value(message)}};
    if (!fix.empty()) content["fix"] = Json::Value(fix);
    outcome.content = Json::Value(std::move(content));
    return outcome;
}

Json::Value StringSchema(std::string_view description) {
    return Json::Value(Json::JsonObject{
        {"type", "string"}, {"description", Json::Value(description)}});
}

Json::Value EnumSchema(std::string_view description, const std::vector<std::string>& values) {
    Json::Value schema = StringSchema(description);
    schema["enum"] = Json::Value(values);
    return schema;
}

Json::Value ArraySchema(std::string_view description, Json::Value items) {
    return Json::Value(Json::JsonObject{
        {"type", "array"}, {"description", Json::Value(description)}, {"items", std::move(items)}});
}

Json::Value ObjectSchema(Json::JsonObject properties) {
    Json::JsonArray required;
    for (const auto& [name, child] : properties) required.push_back(Json::Value(name));
    return Json::Value(Json::JsonObject{
        {"type", "object"}, {"properties", Json::Value(std::move(properties))},
        {"required", Json::Value(std::move(required))}, {"additionalProperties", false}});
}

std::string SchemaProblem(const Json::Value& schema, const Json::Value& value) {
    return ProblemAt(schema, value, "input");
}

bool HoldsAny(const std::set<std::string>& held, const std::vector<std::string>& wanted) {
    return wanted.empty()
        || std::any_of(wanted.begin(), wanted.end(),
               [&](const std::string& permission) { return held.count(permission) > 0; });
}

ToolSet::ToolSet(std::vector<AssistantTool> tools, const std::set<std::string>& permissions,
    const ToolLoading& loading, bool searchOffered, bool pick) {
    for (AssistantTool& tool : tools) {
        if (!HoldsAny(permissions, tool.permissions)) continue;
        Require(tool, !tool.name.empty() && Find(tool.name) == nullptr, "needs a name of its own");
        Require(tool, tool.name != Claude::kToolSearchToolName, "has the name of Claude's tool search");
        Require(tool, static_cast<bool>(tool.run), "has nothing to run");
        Require(tool, (tool.kind == ToolKind::Confirm) == static_cast<bool>(tool.buildCard),
            "needs a card if it's a confirm tool, and only then");
        Require(tool, Member(tool.schema, "properties") != nullptr && IsClosed(tool.schema),
            "has a schema that allows fields it doesn't list");
        tools_.push_back(std::move(tool));
    }

    // By the size of what this person has, not of what the site has.
    const bool sized = loading.deferOver > 0;
    const bool large = sized && tools_.size() > loading.deferOver;
    const bool picks = pick && tools_.size() > loading.pickOver;
    std::set<std::string> wanted;
    for (const AssistantTool& tool : tools_) {
        const bool always = std::find(loading.alwaysLoaded.begin(), loading.alwaysLoaded.end(),
            tool.name) != loading.alwaysLoaded.end();
        const auto area = loading.areas.find(tool.name);
        const bool hasArea = area != loading.areas.end() && !area->second.empty();
        if (hasArea) areas_[tool.name] = area->second;
        if (!always && (pick ? picks && hasArea : large || (!sized && tool.deferred))) wanted.insert(tool.name);
    }
    if (searchOffered) deferred_ = std::move(wanted);
    else loadedForLackOfSearch_ = !wanted.empty();

    Json::JsonArray json;
    if (!deferred_.empty()) {
        // First, and never deferred itself: a request needs one tool that isn't.
        json.push_back(Json::Value(Json::JsonObject{
            {"type", Claude::kToolSearchToolType}, {"name", Claude::kToolSearchToolName}}));
    }
    for (const AssistantTool& tool : tools_) {
        Json::JsonObject one{{"name", tool.name}, {"description", tool.description},
            {"input_schema", tool.schema}};
        // Only when it's so: a tool that isn't deferred goes out as it always has.
        if (deferred_.count(tool.name) > 0) one["defer_loading"] = Json::Value(true);
        json.push_back(Json::Value(std::move(one)));
        definitionBytes_[tool.name] = json.back().ToString().size();
    }
    if (!json.empty()) toolsJson_ = Json::Value(std::move(json)).ToString();
    hash_ = Aws::Sha256Hex(toolsJson_);
}

std::string ToolSet::AreaOf(std::string_view name) const {
    const auto found = areas_.find(name);
    return found == areas_.end() ? "" : found->second;
}

size_t ToolSet::DefinitionBytes(std::string_view name) const {
    const auto found = definitionBytes_.find(name);
    return found == definitionBytes_.end() ? 0 : found->second;
}

const AssistantTool* ToolSet::Find(std::string_view name) const {
    const auto found = std::find_if(tools_.begin(), tools_.end(),
        [&](const AssistantTool& tool) { return tool.name == name; });
    return found == tools_.end() ? nullptr : &*found;
}

}  // namespace Assistant
