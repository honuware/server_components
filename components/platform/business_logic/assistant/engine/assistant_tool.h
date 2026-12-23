#pragma once

#include <cstddef>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "util/json_value.h"

namespace Assistant {

// What calling a tool does (Adding an AI Helpdesk, 2.3).
enum class ToolKind {
    Read,     // looks something up, as the person
    Cart,     // adds lines to the person's cart, in their browser
    Page,     // opens, fills in or points at something in their browser
    Confirm,  // changes something, once the person presses Confirm on its card
};

// What a tool answered.
struct ToolOutcome {
    enum class Kind {
        Result,          // `content` is the answer
        BrowserAction,   // `action` is for the browser; `content` tells the model
        PendingConfirm,  // `card` is put to the person; nothing has changed yet
        Refused,         // the site said no; `content` says why
    };
    Kind kind = Kind::Result;
    Json::Value content;
    Json::Value action;
    Json::Value card;

    static ToolOutcome Result(Json::Value content);
    static ToolOutcome BrowserAction(Json::Value action, Json::Value content);
    static ToolOutcome PendingConfirm(Json::Value card);
    // {"refused": code, "message": message, "fix": fix}: `message` is for the
    // person to hear, and `fix` names the page that puts it right, if one does.
    static ToolOutcome Refused(
        std::string_view code, std::string_view message, std::string_view fix = "");
};

// One tool, already bound to the person it runs as.
struct AssistantTool {
    using Function = std::function<ToolOutcome(const Json::Value& input)>;

    std::string name;  // area_verb, such as "page_open"
    std::string description;
    // JSON schema of the input: an object that allows no other fields
    // (ObjectSchema). Its input is checked against it before anything runs.
    Json::Value schema;
    // A person needs one of these; with none, everyone signed in has the tool.
    std::vector<std::string> permissions;
    ToolKind kind = ToolKind::Read;
    std::string stepLabel;  // for the panel: "Looked up openings"
    // Runs it. For a Confirm tool, only after the person pressed Confirm. Never
    // called with a database transaction open, so it opens its own.
    Function run;
    // Confirm tools only: reads what would change and answers PendingConfirm, or
    // Result or Refused when there is nothing to confirm. Changes nothing.
    Function buildCard;
};

// Schemas for tool inputs. No lengths or list sizes: the API doesn't enforce
// them, so a tool checks those itself.
Json::Value StringSchema(std::string_view description);
Json::Value EnumSchema(std::string_view description, const std::vector<std::string>& values);
Json::Value ArraySchema(std::string_view description, Json::Value items);
// Every property is required, and nothing else is allowed.
Json::Value ObjectSchema(Json::JsonObject properties);

// What is wrong with `value` for `schema`, for the model to read; empty when
// nothing is. Knows type (one or a list), properties, required,
// additionalProperties, enum and items.
std::string SchemaProblem(const Json::Value& schema, const Json::Value& value);

bool HoldsAny(const std::set<std::string>& held, const std::vector<std::string>& wanted);

// The tools one person has. None is sent with "strict": true: the API compiles all
// strict schemas of a request together, within a size it doesn't publish, and it
// refused every request with a member's first 20 tools strict ("The compiled
// grammar is too large"). The server checks every input itself (SchemaProblem),
// and what is wrong goes back to the model to put right.
class ToolSet {
public:
    ToolSet() = default;
    // Keeps the tools `permissions` allow, in order. Throws std::logic_error for
    // a tool that isn't put together right: a second one of the same name, no
    // function to run, or a schema that allows fields it doesn't list.
    ToolSet(std::vector<AssistantTool> tools, const std::set<std::string>& permissions);

    // nullptr when the person has no such tool.
    const AssistantTool* Find(std::string_view name) const;
    const std::vector<AssistantTool>& Tools() const { return tools_; }

    // The request's `tools`, the same bytes for the same tools.
    const std::string& ToolsJson() const { return toolsJson_; }
    const std::string& Hash() const { return hash_; }

private:
    std::vector<AssistantTool> tools_;
    std::string toolsJson_;
    std::string hash_;
};

}  // namespace Assistant
