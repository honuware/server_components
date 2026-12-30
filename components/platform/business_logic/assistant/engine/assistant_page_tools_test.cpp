#include "business_logic/assistant/engine/assistant_page_tools.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "util/claude/claude_stand_in.h"
#include "util/claude/raw_json.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

struct PageBench {
    explicit PageBench(const std::set<std::string>& permissions = {})
        : tools(MakePageTools(Assistant::Test::MakeCatalogs().For(permissions), page), permissions) {}

    // As the engine calls it: the schema first, then the tool.
    ToolOutcome Run(const char* name, const char* input) {
        const Json::Value value = Json::Value::FromText(input);
        const std::string problem = SchemaProblem(tools.Find(name)->schema, value);
        return problem.empty() ? tools.Find(name)->run(value) : ToolOutcome::Refused("bad_input", problem);
    }
    std::string Refusal(const char* name, const char* input) {
        const ToolOutcome outcome = Run(name, input);
        EXPECT_EQ(outcome.kind, ToolOutcome::Kind::Refused) << input;
        return outcome.content.ToString();
    }

    std::shared_ptr<PageState> page = std::make_shared<PageState>();
    ToolSet tools;
};

TEST(AssistantPageToolsTest, ThePersonsOwnPagesAreTheOnlyChoices) {
    const PageBench member;
    EXPECT_THAT(member.tools.ToolsJson(), Not(HasSubstr("report")));
    const PageBench manager({"view_reports"});
    EXPECT_THAT(manager.tools.ToolsJson(), HasSubstr(R"("enum":["home","booking","reports"])"));
    EXPECT_THAT(manager.tools.ToolsJson(), HasSubstr(R"("enum":["cancel-button","export-button"])"));

    // An empty list of choices isn't a schema the API takes.
    const ToolSet none(MakePageTools({}, std::make_shared<PageState>()), {});
    ASSERT_EQ(none.Tools().size(), 1u);
    EXPECT_NE(none.Find("page_show_choices"), nullptr);
}

TEST(AssistantPageToolsTest, OpenBuildsThePathAndKeepsTheStateApart) {
    PageBench bench;
    const ToolOutcome opened = bench.Run("page_open",
        R"({"route":"booking","params":[{"name":"id","value":"7"},{"name":"forPersonId","value":"3"}]})");
    EXPECT_EQ(opened.kind, ToolOutcome::Kind::BrowserAction);
    EXPECT_EQ(opened.action.ToString(),
        R"({"path":"/bookings/7","route":"booking","state":{"forPersonId":"3"},"type":"open_page"})");
    EXPECT_EQ(bench.page->route, "booking");

    PageBench other;
    EXPECT_THAT(other.Refusal("page_open", R"({"route":"reports","params":[]})"), HasSubstr("allowed"));
    EXPECT_THAT(other.Refusal("page_open", R"({"route":"booking","params":[]})"), HasSubstr("needs id"));
    other.Refusal("page_open", R"({"route":"home","params":[],"url":"https://example.com"})");
    other.Refusal("page_open",
        R"({"route":"booking","params":[{"name":"id","value":"7"},{"name":"id","value":"8"}]})");
    EXPECT_EQ(other.page->route, "");
}

TEST(AssistantPageToolsTest, OpenSaysWhichPagesNeedAnIdAndARefusalNamesTheTool) {
    PageBench bench;
    EXPECT_THAT(bench.tools.Find("page_open")->description,
        HasSubstr("look it up first: booking needs id (which booking, from things_find)."));
    EXPECT_THAT(bench.tools.Find("page_open")->description, Not(HasSubstr("home")));
    for (const char* input : {R"({"route":"booking","params":[]})",
             R"({"route":"booking","params":[{"name":"id","value":""}]})",
             R"({"route":"booking","params":[{"name":"booking","value":"massage"}]})",
             R"({"route":"booking","params":[{"name":"id","value":"massage"}]})"}) {
        EXPECT_THAT(bench.Refusal("page_open", input), HasSubstr("which booking. Call things_find"));
    }

    AssistantCatalogs plain;
    CatalogRoute home;
    home.name = "home";
    home.path = "/";
    plain.routes = {home};
    const ToolSet tools(MakePageTools(plain, std::make_shared<PageState>()), {});
    EXPECT_THAT(tools.Find("page_open")->description, Not(HasSubstr("look it up first")));
}

// The stand-in's own rules, for a site with the two pages they open.
TEST(AssistantPageToolsTest, OpenTakesWhatTheStandInsRulesSend) {
    AssistantCatalogs catalogs;
    CatalogRoute service;
    service.name = "service_booking";
    service.path = "/shop/service/:productId";
    service.parameters = {{{"productId", ValueType::Id, {}}, CatalogParameter::Place::Path, true},
        {{"provider", ValueType::Id, {}}, CatalogParameter::Place::Query, false},
        {{"date", ValueType::Date, {}}, CatalogParameter::Place::Query, false}};
    CatalogRoute bookings;
    bookings.name = "my_bookings";
    bookings.path = "/my/events";
    bookings.parameters = {{{"booking", ValueType::Id, {}}, CatalogParameter::Place::Query, false}};
    catalogs.routes = {service, bookings};
    PageBench bench;
    bench.tools = ToolSet(MakePageTools(catalogs, bench.page), {});

    const std::map<std::string, std::string> results = {
        {"services_find", R"({"services":[{"product_id":5,"name":"Massage"}]})"},
        {"services_find_openings",
            R"({"openings":[{"date":"2026-12-29","provider_person_id":9,"provider":"Caleb"}]})"},
        {"account_find_bookings", R"({"bookings":[{"booking_id":21,"name":"Massage"}]})"}};
    const auto pathFor = [&](const std::string& words) -> std::string {
        Claude::RulesClaude claude(Claude::BuiltInRules());
        Claude::MessagesRequest request;
        request.messages.push_back({Claude::Role::User, Claude::JsonString(words)});
        for (int step = 0; step < 5; ++step) {
            const Claude::Response reply = claude.Send(request).response.value();
            if (reply.toolCalls.empty()) return "no page: " + reply.text;
            const Claude::ToolCall& call = reply.toolCalls[0];
            if (call.name == "page_open") {
                const ToolOutcome opened = bench.Run("page_open", call.inputJson.c_str());
                return opened.kind == ToolOutcome::Kind::BrowserAction
                    ? opened.action["path"].Get<std::string>() : opened.content.ToString();
            }
            request.messages.push_back({Claude::Role::Assistant, reply.contentJson});
            request.messages.push_back({Claude::Role::User, R"([{"type":"tool_result","tool_use_id":)"
                + Claude::JsonString(call.id) + R"(,"content":)" + Claude::JsonString(results.at(call.name)) + "}]"});
        }
        return "no page";
    };
    EXPECT_EQ(pathFor("Any massage openings Tuesday afternoon?"),
        "/shop/service/5?provider=9&date=2026-12-29");
    EXPECT_EQ(pathFor("Cancel my booking"), "/my/events?booking=21");
}

TEST(AssistantPageToolsTest, AFormIsFilledOnlyOnItsPageAndOnlyItsFields) {
    PageBench bench;
    const char* good = R"({"form":"booking_note","values":[{"field":"size","value":"large"}]})";
    EXPECT_THAT(bench.Refusal("page_fill_form", good), HasSubstr("Open that page first"));
    bench.page->route = "booking";
    EXPECT_EQ(bench.Run("page_fill_form", good).action.ToString(),
        R"({"form":"booking_note","route":"booking","type":"fill_form","values":{"size":"large"}})");
    EXPECT_THAT(bench.Refusal("page_fill_form",
                    R"({"form":"booking_note","values":[{"field":"card","value":"4111"}]})"),
        HasSubstr("no field card"));
    bench.Refusal("page_fill_form", R"({"form":"booking_note","values":[{"field":"size","value":"huge"}]})");
    bench.Refusal("page_fill_form", R"({"form":"booking_note","values":[]})");
    bench.Refusal("page_fill_form", R"({"form":"report_filter","values":[]})");
}

TEST(AssistantPageToolsTest, PointingNeedsTheAnchorsOwnPage) {
    PageBench bench({"view_reports"});
    bench.page->route = "booking";
    EXPECT_EQ(bench.Run("page_point_to", R"({"anchor":"cancel-button"})").action.ToString(),
        R"({"anchor":"cancel-button","type":"point_to"})");
    EXPECT_THAT(bench.Refusal("page_point_to", R"({"anchor":"export-button"})"),
        HasSubstr("isn't on the page"));
    bench.Refusal("page_point_to", R"({"anchor":"pay-button"})");
    // In the same turn, on the page page_open is opening.
    bench.Run("page_open", R"({"route":"reports","params":[]})");
    EXPECT_EQ(bench.Run("page_point_to", R"({"anchor":"export-button"})").kind,
        ToolOutcome::Kind::BrowserAction);
}

TEST(AssistantPageToolsTest, ChoicesAreTwoToSixShortDifferentLabels) {
    PageBench bench;
    EXPECT_EQ(bench.Run("page_show_choices", R"({"choices":["2 PM","3 PM"]})").action.ToString(),
        R"({"choices":["2 PM","3 PM"],"type":"show_choices"})");
    bench.Refusal("page_show_choices", R"({"choices":["2 PM"]})");
    bench.Refusal("page_show_choices", R"({"choices":["1","2","3","4","5","6","7"]})");
    bench.Refusal("page_show_choices", R"({"choices":["same","same"]})");
    bench.Refusal("page_show_choices", R"({"choices":["ok"," "]})");
    const std::string longLabel(41, 'x');
    bench.Refusal("page_show_choices", (R"({"choices":["ok",")" + longLabel + R"("]})").c_str());
}

}  // namespace
}  // namespace Assistant
