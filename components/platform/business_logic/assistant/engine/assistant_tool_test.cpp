#include "business_logic/assistant/engine/assistant_tool.h"

#include <stdexcept>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

Json::Value Parse(const char* json) { return Json::Value::FromText(json); }

TEST(AssistantToolTest, APersonGetsOnlyTheToolsTheirPermissionsAllow) {
    const auto log = std::make_shared<Assistant::Test::ToolLog>();
    const ToolSet member(Assistant::Test::MakeSiteTools(log), {});
    EXPECT_NE(member.Find("things_find"), nullptr);
    EXPECT_EQ(member.Find("staff_find"), nullptr);
    EXPECT_EQ(member.Find("thing_change"), nullptr);
    EXPECT_THAT(member.ToolsJson(), Not(HasSubstr("staff_find")));

    const ToolSet staff(Assistant::Test::MakeSiteTools(log), {"staff_access", "other"});
    EXPECT_NE(staff.Find("staff_find"), nullptr);
    EXPECT_THAT(staff.ToolsJson(), HasSubstr("staff_find"));
    EXPECT_NE(staff.Hash(), member.Hash());
    EXPECT_EQ(member.Hash(), ToolSet(Assistant::Test::MakeSiteTools(log), {"other"}).Hash());
}

TEST(AssistantToolTest, NoMoreToolsAreStrictThanTheApiTakes) {
    std::vector<AssistantTool> tools;
    for (int i = 0; i < 25; ++i) {
        AssistantTool tool = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
        tool.name = "tool_" + std::to_string(i);
        tools.push_back(tool);
    }
    const Json::Value json = Json::Value::FromText(ToolSet(tools, {}).ToolsJson());
    size_t strict = 0;
    for (const Json::Value& tool : json.GetArray()) {
        strict += tool.GetChildren().count("strict");
        EXPECT_EQ(tool["input_schema"]["additionalProperties"], Json::Value(false));
    }
    EXPECT_EQ(json.GetArray().size(), 25u);
    EXPECT_EQ(strict, kMostStrictTools);
}

TEST(AssistantToolTest, ABadlyMadeToolIsRefusedAtOnce) {
    const auto good = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
    EXPECT_THROW(ToolSet({good, good}, {}), std::logic_error);
    AssistantTool tool = good;
    tool.run = nullptr;
    EXPECT_THROW(ToolSet({tool}, {}), std::logic_error);
    tool = good;
    tool.kind = ToolKind::Confirm;  // without a card
    EXPECT_THROW(ToolSet({tool}, {}), std::logic_error);
    tool = good;
    tool.schema["additionalProperties"] = Json::Value(true);
    EXPECT_THROW(ToolSet({tool}, {}), std::logic_error);
}

TEST(AssistantToolTest, InputsAreCheckedAgainstTheSchema) {
    const Json::Value schema = ObjectSchema({
        {"kind", EnumSchema("k", {"a", "b"})},
        {"rows", ArraySchema("r", ObjectSchema({{"name", StringSchema("n")}}))},
    });
    EXPECT_EQ(SchemaProblem(schema, Parse(R"({"kind":"a","rows":[{"name":"x"}]})")), "");
    EXPECT_THAT(SchemaProblem(schema, Parse(R"({"kind":"a","rows":[],"extra":1})")),
        HasSubstr("doesn't take"));
    EXPECT_THAT(SchemaProblem(schema, Parse(R"({"kind":"a","rows":[{"name":"x","y":1}]})")),
        HasSubstr("rows[0]"));
    EXPECT_THAT(SchemaProblem(schema, Parse(R"({"kind":"a"})")), HasSubstr("has no rows"));
    EXPECT_THAT(SchemaProblem(schema, Parse(R"({"kind":"c","rows":[]})")), HasSubstr("allowed"));
    EXPECT_THAT(SchemaProblem(schema, Parse(R"({"kind":1,"rows":[]})")), HasSubstr("type"));
    EXPECT_THAT(SchemaProblem(schema, Parse(R"([])")), HasSubstr("type"));

    const Json::Value nullable = Parse(R"({"type":["integer","null"]})");
    EXPECT_EQ(SchemaProblem(nullable, Json::Value(nullptr)), "");
    EXPECT_EQ(SchemaProblem(nullable, Json::Value(3)), "");
    EXPECT_NE(SchemaProblem(nullable, Json::Value("3")), "");
}

TEST(AssistantToolTest, ARefusalSaysWhyAndWhereToFixIt) {
    const ToolOutcome outcome = ToolOutcome::Refused("no_waiver", "Sign first.", "waivers");
    EXPECT_EQ(outcome.kind, ToolOutcome::Kind::Refused);
    EXPECT_EQ(outcome.content.ToString(),
        R"({"fix":"waivers","message":"Sign first.","refused":"no_waiver"})");
}

}  // namespace
}  // namespace Assistant
