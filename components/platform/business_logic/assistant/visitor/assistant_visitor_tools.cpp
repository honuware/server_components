#include "business_logic/assistant/visitor/assistant_visitor_tools.h"

#include <stdexcept>
#include <string>
#include <utility>

namespace Assistant {

namespace {

void Require(bool good, const std::string& what) {
    if (!good) throw std::logic_error("the visitors' helpdesk: " + what);
}

}  // namespace

void RequireVisitorCatalogs(const AssistantCatalogs& catalogs, const VisitorHandOff& handOff) {
    Require(!catalogs.routes.empty(), "it needs a page");
    for (const CatalogRoute& route : catalogs.routes) {
        Require(route.permissions.empty(), "page '" + route.name + "' isn't open to everybody");
    }
    for (const CatalogForm& form : catalogs.forms) {
        Require(form.name == handOff.form, "form '" + form.name + "' isn't the hand-off's");
    }
    if (handOff.form.empty()) return;
    const CatalogForm* form = catalogs.FindForm(handOff.form);
    Require(form != nullptr && form->permissions.empty() && form->route == handOff.route
            && catalogs.FindRoute(form->route) != nullptr,
        "the hand-off's form '" + handOff.form + "' isn't on one of its pages");
}

std::vector<AssistantTool> MakeVisitorTools(const AssistantCatalogs& catalogs,
    std::shared_ptr<PageState> page, std::vector<AssistantTool> siteTools) {
    std::vector<AssistantTool> tools;
    for (AssistantTool& tool : MakePageTools(catalogs, std::move(page))) {
        if (tool.name == "page_open" || tool.name == "page_fill_form") {
            tools.push_back(std::move(tool));
        }
    }
    for (AssistantTool& tool : siteTools) {
        Require(tool.kind == ToolKind::Read, "tool '" + tool.name + "' does more than look things up");
        Require(tool.permissions.empty(), "tool '" + tool.name + "' needs a permission");
        tools.push_back(std::move(tool));
    }
    return tools;
}

}  // namespace Assistant
