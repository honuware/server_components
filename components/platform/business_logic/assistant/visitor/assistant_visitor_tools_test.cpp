#include "business_logic/assistant/visitor/assistant_visitor_tools.h"

#include <stdexcept>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"

namespace Assistant {
namespace {

using ::testing::ElementsAre;

const VisitorHandOff kHandOff{"contact_us", "contact"};

AssistantCatalogs PublicPages() {
    AssistantCatalogs catalogs;
    CatalogRoute home;
    home.name = "home";
    home.title = "Home";
    home.path = "/";
    CatalogRoute contact;
    contact.name = "contact";
    contact.title = "Contact us";
    contact.path = "/contact";
    contact.anchors = {{"send-button", "Send"}};
    catalogs.routes = {home, contact};
    catalogs.forms = {{"contact_us", "contact", {{"message", ValueType::Text, {}}}, {}}};
    return catalogs;
}

std::vector<std::string> Names(const std::vector<AssistantTool>& tools) {
    std::vector<std::string> names;
    for (const AssistantTool& tool : tools) names.push_back(tool.name);
    return names;
}

// things_find, cart_add, thing_change (confirm) and staff_find (a permission).
AssistantTool SiteTool(const std::string& name) {
    for (AssistantTool& tool : Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>())) {
        if (tool.name == name) return tool;
    }
    throw std::invalid_argument(name);
}

TEST(AssistantVisitorToolsTest, AVisitorOpensPagesFillsInTheFormAndLooksThingsUp) {
    const auto page = std::make_shared<PageState>();
    EXPECT_THAT(Names(MakeVisitorTools(PublicPages(), page, {SiteTool("things_find")})),
        ElementsAre("page_open", "page_fill_form", "things_find"));
    AssistantCatalogs noForm = PublicPages();
    noForm.forms.clear();
    EXPECT_THAT(Names(MakeVisitorTools(noForm, page, {})), ElementsAre("page_open"));
}

TEST(AssistantVisitorToolsTest, NoCartConfirmOrStaffToolIsEverAVisitors) {
    const auto page = std::make_shared<PageState>();
    for (const char* name : { "cart_add", "thing_change", "staff_find" }) {
        EXPECT_THROW(MakeVisitorTools(PublicPages(), page, {SiteTool(name)}), std::logic_error) << name;
    }
    AssistantTool open = SiteTool("thing_change");
    open.permissions.clear();
    EXPECT_THROW(MakeVisitorTools(PublicPages(), page, {open}), std::logic_error)
        << "a confirm tool anyone signed in has is no visitor's either";
}

TEST(AssistantVisitorToolsTest, OnlyPublicPagesAndTheHandOffsFormAreAVisitors) {
    EXPECT_NO_THROW(RequireVisitorCatalogs(PublicPages(), kHandOff));
    EXPECT_THROW(RequireVisitorCatalogs({}, {}), std::logic_error);
    EXPECT_THROW(RequireVisitorCatalogs(Assistant::Test::MakeCatalogs(), {}), std::logic_error)
        << "it has a page that needs view_reports";

    AssistantCatalogs noForm = PublicPages();
    noForm.forms.clear();
    EXPECT_NO_THROW(RequireVisitorCatalogs(noForm, {}));
    EXPECT_THROW(RequireVisitorCatalogs(noForm, kHandOff), std::logic_error);
    EXPECT_THROW(RequireVisitorCatalogs(PublicPages(), {}), std::logic_error)
        << "a form that isn't the hand-off's";
    EXPECT_THROW(RequireVisitorCatalogs(PublicPages(), {"contact_us", "home"}), std::logic_error);
    AssistantCatalogs lost = PublicPages();
    lost.routes.pop_back();
    EXPECT_THROW(RequireVisitorCatalogs(lost, kHandOff), std::logic_error);
}

}  // namespace
}  // namespace Assistant
