#include "business_logic/assistant/engine/assistant_page_tools.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "business_logic/assistant/engine/assistant_text.h"

namespace Assistant {

namespace {

constexpr size_t kFewestChoices = 2;
constexpr size_t kMostChoices = 6;
constexpr size_t kLongestChoice = 40;

Json::Value Done(std::string_view what) {
    return Json::Value(Json::JsonObject{{"done", Json::Value(what)}});
}

ToolOutcome BadInput(const std::string& what) {
    return ToolOutcome::Refused("bad_input", what);
}

// [{nameKey: "a", "value": "b"}, ...] as a map. False when a name comes twice.
bool ReadPairs(const Json::Value& list, std::string_view nameKey,
    std::map<std::string, std::string>& pairs) {
    for (const Json::Value& pair : list.GetArray()) {
        if (!pairs.emplace(pair[nameKey].Get<std::string>(), pair["value"].Get<std::string>()).second) {
            return false;
        }
    }
    return true;
}

Json::Value PairsSchema(std::string_view description, const std::string& nameKey) {
    return ArraySchema(description,
        ObjectSchema({{nameKey, StringSchema("Its name")}, {"value", StringSchema("Its value, as text")}}));
}

AssistantTool OpenPage(
    std::shared_ptr<const AssistantCatalogs> mine, std::shared_ptr<PageState> page) {
    std::vector<std::string> names;
    std::string needs;
    for (const CatalogRoute& route : mine->routes) {
        names.push_back(route.name);
        const std::string need = NeedsText(route);
        if (!need.empty()) needs += (needs.empty() ? "" : "; ") + need;
    }
    AssistantTool tool;
    tool.name = "page_open";
    tool.kind = ToolKind::Page;
    tool.stepLabel = "Opened a page";
    tool.description =
        "Opens a page of this website in the person's browser. Use it when they want to see or do "
        "something there. It never presses anything on the page.";
    if (!needs.empty()) {
        tool.description += " Some pages can't open without a value in params, so look it up first: "
            + needs + ".";
    }
    tool.schema = ObjectSchema({
        {"route", EnumSchema("The page, by its name in the site map", names)},
        {"params", PairsSchema(
            "The values the site map lists for that page, such as an id from a tool result. "
            "Empty when it needs none.", "name")},
    });
    tool.run = [mine, page](const Json::Value& input) {
        const CatalogRoute* route = mine->FindRoute(input["route"].Get<std::string>());
        if (route == nullptr) return BadInput("There is no such page for this person.");
        std::map<std::string, std::string> values;
        if (!ReadPairs(input["params"], "name", values)) {
            return BadInput("The same param is given twice.");
        }
        std::string problem;
        const std::optional<std::string> path = BuildPath(*route, values, &problem);
        if (!path) return BadInput(problem);
        Json::JsonObject state;
        for (const CatalogParameter& parameter : route->parameters) {
            const auto value = values.find(parameter.value.name);
            if (parameter.place == CatalogParameter::Place::State && value != values.end()) {
                state[parameter.value.name] = value->second;
            }
        }
        page->route = route->name;
        return ToolOutcome::BrowserAction(
            Json::Value(Json::JsonObject{{"type", "open_page"}, {"route", route->name},
                {"path", *path}, {"state", Json::Value(std::move(state))}}),
            Done("The browser is opening " + route->title + "."));
    };
    return tool;
}

AssistantTool FillForm(
    std::shared_ptr<const AssistantCatalogs> mine, std::shared_ptr<PageState> page) {
    std::vector<std::string> names;
    for (const CatalogForm& form : mine->forms) names.push_back(form.name);
    AssistantTool tool;
    tool.name = "page_fill_form";
    tool.kind = ToolKind::Page;
    tool.stepLabel = "Filled in the form";
    tool.description =
        "Fills in fields of a form on the page that is open, or that page_open is opening. It never "
        "saves or submits: tell the person to check the form and press its button.";
    tool.schema = ObjectSchema({
        {"form", EnumSchema("The form", names)},
        {"values", PairsSchema("The fields to fill in", "field")},
    });
    tool.run = [mine, page](const Json::Value& input) {
        const CatalogForm* form = mine->FindForm(input["form"].Get<std::string>());
        if (form == nullptr) return BadInput("There is no such form for this person.");
        if (form->route != page->route) {
            return BadInput("That form is on " + form->route + ". Open that page first.");
        }
        std::map<std::string, std::string> values;
        if (!ReadPairs(input["values"], "field", values) || values.empty()) {
            return BadInput("Give each field to fill in once, and at least one.");
        }
        Json::JsonObject filled;
        for (const auto& [name, text] : values) {
            const auto field = std::find_if(form->fields.begin(), form->fields.end(),
                [&name = name](const CatalogValue& one) { return one.name == name; });
            if (field == form->fields.end()) {
                return BadInput("The form has no field " + name + " to fill in.");
            }
            if (!FitsType(*field, text)) return BadInput("The value for " + name + " doesn't fit it.");
            filled[name] = text;
        }
        return ToolOutcome::BrowserAction(
            Json::Value(Json::JsonObject{{"type", "fill_form"}, {"form", form->name},
                {"route", form->route}, {"values", Json::Value(std::move(filled))}}),
            Done("The fields are filled in and nothing is saved. The person checks the form and "
                 "presses its button."));
    };
    return tool;
}

AssistantTool PointTo(
    std::shared_ptr<const AssistantCatalogs> mine, std::shared_ptr<PageState> page) {
    std::set<std::string> names;
    for (const CatalogRoute& route : mine->routes) {
        for (const CatalogAnchor& anchor : route.anchors) names.insert(anchor.name);
    }
    AssistantTool tool;
    tool.name = "page_point_to";
    tool.kind = ToolKind::Page;
    tool.stepLabel = "Pointed it out";
    tool.description =
        "Scrolls to a button or section of the page that is open and outlines it for a few seconds. "
        "It never presses it.";
    tool.schema = ObjectSchema({
        {"anchor", EnumSchema("The button or section, by its name in the site map",
            std::vector<std::string>(names.begin(), names.end()))},
    });
    tool.run = [mine, page](const Json::Value& input) {
        const std::string name = input["anchor"].Get<std::string>();
        if (const CatalogRoute* route = mine->FindRoute(page->route)) {
            for (const CatalogAnchor& anchor : route->anchors) {
                if (anchor.name != name) continue;
                return ToolOutcome::BrowserAction(
                    Json::Value(Json::JsonObject{{"type", "point_to"}, {"anchor", name}}),
                    Done("It is outlined: " + anchor.label + "."));
            }
        }
        return BadInput("That isn't on the page that is open. Open its page first.");
    };
    return tool;
}

AssistantTool ShowChoices() {
    AssistantTool tool;
    tool.name = "page_show_choices";
    tool.kind = ToolKind::Page;
    tool.stepLabel = "Offered choices";
    tool.description =
        "Shows 2 to 6 buttons under your reply, for picking one of a few times, sizes or people. "
        "Pressing one sends its label as the person's next message.";
    tool.schema = ObjectSchema({
        {"choices", ArraySchema("The buttons' labels, up to 40 characters each",
            StringSchema("A label"))},
    });
    tool.run = [](const Json::Value& input) {
        const Json::JsonArray& choices = input["choices"].GetArray();
        std::set<std::string> labels;
        for (const Json::Value& choice : choices) {
            const std::string label = choice.Get<std::string>();
            if (IsBlank(label) || CharacterCount(label) > kLongestChoice) {
                return BadInput("Each choice needs a label of 1 to 40 characters.");
            }
            labels.insert(label);
        }
        if (choices.size() < kFewestChoices || choices.size() > kMostChoices
            || labels.size() != choices.size()) {
            return BadInput("Give 2 to 6 different choices.");
        }
        return ToolOutcome::BrowserAction(
            Json::Value(Json::JsonObject{{"type", "show_choices"}, {"choices", Json::Value(choices)}}),
            Done("The buttons are under your reply."));
    };
    return tool;
}

}  // namespace

std::vector<AssistantTool> MakePageTools(
    const AssistantCatalogs& mine, std::shared_ptr<PageState> page) {
    const auto catalogs = std::make_shared<const AssistantCatalogs>(mine);
    const bool hasAnchors = std::any_of(mine.routes.begin(), mine.routes.end(),
        [](const CatalogRoute& route) { return !route.anchors.empty(); });
    std::vector<AssistantTool> tools;
    if (!mine.routes.empty()) tools.push_back(OpenPage(catalogs, page));
    if (!mine.forms.empty()) tools.push_back(FillForm(catalogs, page));
    if (hasAnchors) tools.push_back(PointTo(catalogs, page));
    tools.push_back(ShowChoices());
    return tools;
}

}  // namespace Assistant
