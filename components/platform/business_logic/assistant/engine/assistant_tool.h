#pragma once

#include <cstddef>
#include <functional>
#include <map>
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
    // Sent with "defer_loading": true: Claude doesn't read it until its tool
    // search finds it, which suits a tool few questions need. ToolLoading says
    // when the mark counts.
    bool deferred = false;
};

// Which of a person's tools Claude reads at once, and which it searches for.
// Claude picks the right tool less well past 30 to 50 of them, so a large set
// sends most of its tools deferred and Claude's tool search tool with them.
// https://platform.claude.com/docs/en/agents-and-tools/tool-use/tool-search-tool
struct ToolLoading {
    // Never deferred, whatever else says so: the few tools most questions need
    // (the documentation says three to five).
    std::vector<std::string> alwaysLoaded;
    // A set of more tools than this defers every tool not in alwaysLoaded, and a
    // set of this many or fewer defers none, a marked one included. 0 is no size
    // at all: then only tools marked `deferred` are.
    size_t deferOver = 0;

    // For a studio that has assistant_pick_tools on (assistant_tool_picker.h), the
    // two above but alwaysLoaded don't count, and these do:
    // Each tool's area, by name: what people do there ("schedules"), with the tools
    // that one job uses together in one area, as an area is loaded whole. A tool
    // without an area is always loaded.
    std::map<std::string, std::string> areas;
    // Someone with this many tools or fewer gets them all loaded, and nothing is
    // picked for them.
    size_t pickOver = 0;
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

// The tools one person has, and how they go out: all loaded, or some deferred
// with Claude's tool search tool ahead of them. With none deferred the request's
// `tools` is what it was before there was any deferring, byte for byte, so the
// prefix Claude has cached for a small set doesn't change. None is sent with "strict": true: the API compiles all
// strict schemas of a request together, within a size it doesn't publish, and it
// refused every request with a member's first 20 tools strict ("The compiled
// grammar is too large"). The server checks every input itself (SchemaProblem),
// and what is wrong goes back to the model to put right.
class ToolSet {
public:
    ToolSet() = default;
    // Keeps the tools `permissions` allow, in order. Throws std::logic_error for
    // a tool that isn't put together right: a second one of the same name, no
    // function to run, a schema that allows fields it doesn't list, or the name
    // of Claude's own search tool. With `searchOffered` false (a source without
    // tool search) nothing is deferred. `pick`: the server loads the areas a
    // message needs, so all that have one go out deferred.
    ToolSet(std::vector<AssistantTool> tools, const std::set<std::string>& permissions,
        const ToolLoading& loading = {}, bool searchOffered = true, bool pick = false);

    // nullptr when the person has no such tool.
    const AssistantTool* Find(std::string_view name) const;
    const std::vector<AssistantTool>& Tools() const { return tools_; }

    // The request's `tools`, the same bytes for the same tools.
    const std::string& ToolsJson() const { return toolsJson_; }
    const std::string& Hash() const { return hash_; }

    // Whether the person's tool `name` goes out deferred.
    bool IsDeferred(std::string_view name) const { return deferred_.count(std::string(name)) > 0; }
    size_t DeferredCount() const { return deferred_.size(); }
    const std::set<std::string>& Deferred() const { return deferred_; }
    // The area of the person's tool `name`; empty for none.
    std::string AreaOf(std::string_view name) const;
    // How long the definition of the person's tool `name` is in `tools`; 0 for none.
    size_t DefinitionBytes(std::string_view name) const;
    // Tools would have been deferred, and every one is loaded only because the
    // source has no tool search.
    bool LoadedForLackOfSearch() const { return loadedForLackOfSearch_; }

private:
    std::vector<AssistantTool> tools_;
    std::string toolsJson_;
    std::string hash_;
    std::set<std::string> deferred_;
    std::map<std::string, std::string, std::less<>> areas_;
    std::map<std::string, size_t, std::less<>> definitionBytes_;
    bool loadedForLackOfSearch_ = false;
};

}  // namespace Assistant
