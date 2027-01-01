#include "business_logic/assistant/engine/assistant_tool.h"

#include <stdexcept>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "util/aws/aws_signature.h"
#include "util/claude/claude_messages.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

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

TEST(AssistantToolTest, NoToolIsStrictSinceTheApiRefusesManyTogether) {
    std::vector<AssistantTool> tools;
    for (int i = 0; i < 25; ++i) {
        AssistantTool tool = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
        tool.name = "tool_" + std::to_string(i);
        tools.push_back(tool);
    }
    const Json::Value json = Json::Value::FromText(ToolSet(tools, {}).ToolsJson());
    for (const Json::Value& tool : json.GetArray()) {
        EXPECT_EQ(tool.GetChildren().count("strict"), 0u);
        EXPECT_EQ(tool["input_schema"]["additionalProperties"], Json::Value(false));
    }
    EXPECT_EQ(json.GetArray().size(), 25u);
}

// A set like the test site's with `count` tools: tool_0, tool_1, ...
std::vector<AssistantTool> ManyTools(int count) {
    std::vector<AssistantTool> tools;
    for (int i = 0; i < count; ++i) {
        AssistantTool tool = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
        tool.name = "tool_" + std::to_string(i);
        tools.push_back(tool);
    }
    return tools;
}

// The body of a request with these tools.
std::string Body(const ToolSet& tools) {
    Claude::MessagesRequest request;
    request.toolsJson = tools.ToolsJson();
    request.system = {{"The rules.", Claude::CacheLifetime::OneHour}};
    request.messages = {{Claude::Role::User, R"("Hi")"}};
    request.cacheConversation = true;
    return Claude::BuildRequestBody(request, "m");
}

// What one of the test site's tools has always gone out as.
std::string AsAlways(const std::string& name) {
    return R"({"description":"For tests.","input_schema":{"additionalProperties":false,)"
           R"("properties":{"text":{"description":"Any text","type":"string"}},)"
           R"("required":["text"],"type":"object"},"name":")" + name + R"("})";
}

TEST(AssistantToolTest, WithNothingDeferredTheRequestIsWhatItAlwaysWas) {
    // Written out, so a change to how a tool is sent can't change both sides.
    const std::string always = "[" + AsAlways("tool_0") + "," + AsAlways("tool_1") + "]";
    const ToolSet plain(ManyTools(2), {});
    EXPECT_EQ(plain.ToolsJson(), always);
    EXPECT_EQ(plain.Hash(), Aws::Sha256Hex(always));
    EXPECT_EQ(plain.DeferredCount(), 0u);

    ToolLoading loading;
    loading.alwaysLoaded = {"tool_0"};
    loading.deferOver = 2;  // two tools aren't more than two
    std::vector<AssistantTool> marked = ManyTools(2);
    marked[1].deferred = true;  // below the size not even a marked one is
    const ToolSet small(marked, {}, loading);
    EXPECT_EQ(small.ToolsJson(), always);
    EXPECT_EQ(small.Hash(), plain.Hash());
    EXPECT_EQ(Body(small), Body(plain));
    EXPECT_THAT(Body(small), Not(HasSubstr("defer_loading")));
    EXPECT_THAT(Body(small), Not(HasSubstr("tool_search")));
    EXPECT_FALSE(small.LoadedForLackOfSearch());

    // A person with no tools still sends none.
    EXPECT_EQ(ToolSet({}, {}, loading).ToolsJson(), "");
}

TEST(AssistantToolTest, AMarkedToolGoesOutDeferredWithTheSearchToolAhead) {
    std::vector<AssistantTool> tools = ManyTools(3);
    tools[1].deferred = true;
    const ToolSet set(tools, {});

    EXPECT_EQ(set.ToolsJson(),
        R"([{"name":"tool_search_tool_bm25","type":"tool_search_tool_bm25_20251119"},)"
            + AsAlways("tool_0") + R"(,{"defer_loading":true,)" + AsAlways("tool_1").substr(1) + ","
            + AsAlways("tool_2") + "]");
    EXPECT_TRUE(set.IsDeferred("tool_1"));
    EXPECT_FALSE(set.IsDeferred("tool_0"));
    EXPECT_FALSE(set.IsDeferred("tool_search_tool_bm25"));
    EXPECT_EQ(set.DeferredCount(), 1u);
    // It is still the person's tool, to run when Claude finds it.
    EXPECT_NE(set.Find("tool_1"), nullptr);
    EXPECT_EQ(set.Find("tool_search_tool_bm25"), nullptr);
    EXPECT_NE(set.Hash(), ToolSet(ManyTools(3), {}).Hash());
    // The API takes it: the search tool is the one that isn't deferred.
    EXPECT_NO_THROW(Body(set));
}

TEST(AssistantToolTest, ASetOverTheSizeDefersAllButTheToolsTheAppKeepsLoaded) {
    ToolLoading loading;
    loading.alwaysLoaded = {"tool_3", "tool_0", "not_a_tool"};
    loading.deferOver = 4;
    std::vector<AssistantTool> tools = ManyTools(5);
    tools[3].deferred = true;  // the app's list wins over the mark

    const ToolSet set(tools, {}, loading);
    EXPECT_EQ(set.DeferredCount(), 3u);
    for (const char* loaded : {"tool_0", "tool_3"}) EXPECT_FALSE(set.IsDeferred(loaded)) << loaded;
    for (const char* deferred : {"tool_1", "tool_2", "tool_4"}) EXPECT_TRUE(set.IsDeferred(deferred)) << deferred;
    const Json::JsonArray sent = Json::Value::FromText(set.ToolsJson()).GetArray();
    ASSERT_EQ(sent.size(), 6u);
    EXPECT_EQ(sent[0]["type"], Json::Value("tool_search_tool_bm25_20251119"));
    EXPECT_EQ(sent[0].GetChildren().count("defer_loading"), 0u);
    for (size_t i = 1; i < sent.size(); ++i) {
        const std::string name = sent[i]["name"].Get<std::string>();
        EXPECT_EQ(sent[i].GetChildren().count("defer_loading"), set.IsDeferred(name) ? 1u : 0u) << name;
        // The whole definition goes out either way: the API searches it.
        EXPECT_EQ(sent[i]["description"], Json::Value("For tests."));
    }

    // At the size, nothing is. The size is of what the person has.
    EXPECT_EQ(ToolSet(ManyTools(4), {}, loading).DeferredCount(), 0u);
    std::vector<AssistantTool> mostlyStaff = ManyTools(5);
    for (int i = 1; i < 5; ++i) mostlyStaff[i].permissions = {"staff_access"};
    EXPECT_EQ(ToolSet(mostlyStaff, {}, loading).ToolsJson(), "[" + AsAlways("tool_0") + "]");
    EXPECT_EQ(ToolSet(mostlyStaff, {"staff_access"}, loading).DeferredCount(), 3u);

    // With every tool deferred the search tool is still there to find them.
    loading.alwaysLoaded.clear();
    const ToolSet all(ManyTools(5), {}, loading);
    EXPECT_EQ(all.DeferredCount(), 5u);
    EXPECT_THAT(all.ToolsJson(), StartsWith(R"([{"name":"tool_search_tool_bm25",)"));
}

TEST(AssistantToolTest, PickingDefersEveryToolThatHasAnArea) {
    ToolLoading loading;
    loading.alwaysLoaded = {"tool_0"};
    loading.areas = {{"tool_0", "first"}, {"tool_1", "first"}, {"tool_2", "second"}, {"tool_3", ""},
        {"not_a_tool", "second"}};
    loading.pickOver = 4;
    loading.deferOver = 1;
    std::vector<AssistantTool> tools = ManyTools(5);
    tools[4].deferred = true;  // no area, so the mark doesn't count either

    const ToolSet set(tools, {}, loading, /*searchOffered=*/true, /*pick=*/true);
    EXPECT_EQ(set.Deferred(), (std::set<std::string>{"tool_1", "tool_2"}));
    EXPECT_THAT(set.ToolsJson(), StartsWith(R"([{"name":"tool_search_tool_bm25",)"));
    EXPECT_EQ(set.AreaOf("tool_1"), "first");
    EXPECT_EQ(set.AreaOf("tool_2"), "second");
    EXPECT_EQ(set.AreaOf("tool_4"), "");
    EXPECT_EQ(set.AreaOf("not_a_tool"), "") << "not one of the person's";

    // With few tools all are loaded, whatever the size for deferring is.
    loading.pickOver = 5;
    const ToolSet few(tools, {}, loading, true, true);
    EXPECT_EQ(few.DeferredCount(), 0u);
    EXPECT_EQ(few.ToolsJson(), ToolSet(ManyTools(5), {}).ToolsJson());

    // Without picking, areas change nothing.
    ToolLoading plain;
    plain.areas = loading.areas;
    EXPECT_EQ(ToolSet(ManyTools(5), {}, plain).ToolsJson(), ToolSet(ManyTools(5), {}).ToolsJson());
    // A source that can't do it gets them all, and the set says why.
    loading.pickOver = 0;
    const ToolSet lacking(tools, {}, loading, /*searchOffered=*/false, true);
    EXPECT_TRUE(lacking.LoadedForLackOfSearch());
    EXPECT_EQ(lacking.ToolsJson(), ToolSet(ManyTools(5), {}).ToolsJson());
}

TEST(AssistantToolTest, AToolsDefinitionIsAsLongAsItIsSent) {
    const ToolSet set(ManyTools(2), {});
    EXPECT_EQ(set.DefinitionBytes("tool_1"), AsAlways("tool_1").size());
    EXPECT_EQ(set.DefinitionBytes("tool_2"), 0u);
}

TEST(AssistantToolTest, ASourceWithoutToolSearchGetsEveryToolLoaded) {
    ToolLoading loading;
    loading.deferOver = 2;
    const ToolSet set(ManyTools(5), {}, loading, /*searchOffered=*/false);
    EXPECT_EQ(set.DeferredCount(), 0u);
    EXPECT_TRUE(set.LoadedForLackOfSearch());
    EXPECT_EQ(set.ToolsJson(), ToolSet(ManyTools(5), {}).ToolsJson());
    EXPECT_EQ(set.Hash(), ToolSet(ManyTools(5), {}).Hash());

    std::vector<AssistantTool> marked = ManyTools(2);
    marked[0].deferred = true;
    const ToolSet markedSet(marked, {}, {}, /*searchOffered=*/false);
    EXPECT_TRUE(markedSet.LoadedForLackOfSearch());
    EXPECT_EQ(markedSet.ToolsJson(), ToolSet(ManyTools(2), {}).ToolsJson());

    // Nothing was to be deferred, so nothing is said.
    EXPECT_FALSE(ToolSet(ManyTools(2), {}, loading, false).LoadedForLackOfSearch());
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
    tool = good;
    tool.name = "tool_search_tool_bm25";  // Claude's own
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
