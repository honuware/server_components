#include "business_logic/assistant/engine/assistant_tool_picker.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "util/claude/claude_stand_in.h"

namespace Assistant {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// The test site's tools for a person with `permissions`, each in an area but for
// the cart's.
ToolSet SiteTools(const std::set<std::string>& permissions = {"change_things"}) {
    ToolLoading loading;
    loading.areas = {{"things_find", "things"}, {"thing_change", "things"}, {"staff_find", "staff"}};
    return ToolSet(Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()), permissions,
        loading, /*searchOffered=*/true, /*pick=*/true);
}

std::string TextOf(const Claude::Message& message) {
    return Json::Value::FromText(message.contentJson)[0]["text"].Get<std::string>();
}

ToolPick PickFor(const std::string& words) {
    return {"Who is asking: an admin.", {{Claude::Role::User, UserContent({}, words)}}, ""};
}

TEST(AssistantToolPickerTest, ItIsAskedWithThePersonsToolsByAreaAndNoOthers) {
    const Claude::MessagesRequest request = PickToolsRequest(SiteTools(), PickFor("Change the mat"));
    EXPECT_TRUE(request.toolsJson.empty()) << "it names tools, and has none to call";
    EXPECT_FALSE(request.toolChanges);
    ASSERT_EQ(request.system.size(), 2u);
    EXPECT_EQ(request.system[1].text,
        "The tools.\n"
        "\nAlways loaded:\ncart_add: For tests.\n"
        "\nFor things:\nthings_find: For tests.\nthing_change: For tests.\n");
    EXPECT_EQ(request.system[1].cache, Claude::CacheLifetime::FiveMinutes);
    const std::string all = Claude::BuildRequestBody(request, "m");
    EXPECT_THAT(all, Not(HasSubstr("staff_find")));
    EXPECT_THAT(Claude::BuildRequestBody(PickToolsRequest(SiteTools({"staff_access"}), PickFor("Hi")), "m"),
        HasSubstr("staff_find"));
}

TEST(AssistantToolPickerTest, ALongDescriptionIsReadOnlyAtItsStart) {
    std::vector<AssistantTool> tools = {
        Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front()};
    const auto list = [&](const std::string& description) {
        tools[0].description = description;
        return PickToolsRequest(ToolSet(tools, {}), PickFor("Hi")).system[1].text;
    };
    EXPECT_THAT(list("Finds " + std::string(kLongestToolStart - 6, 'a')), Not(HasSubstr("...")));
    EXPECT_THAT(list("Finds all " + std::string(kLongestToolStart, 'a')), HasSubstr("things_find: Finds all...\n"));
    EXPECT_THAT(list(std::string(2 * kLongestToolStart, 'a')),
        HasSubstr("things_find: " + std::string(kLongestToolStart, 'a') + "...\n"));
}

TEST(AssistantToolPickerTest, ItReadsWhoAsksAndTheChatWithTheLastWordsApart) {
    ToolPick pick = PickFor("Any mats?");
    pick.messages.push_back({Claude::Role::System, TextContent({"A notice."})});
    pick.messages.push_back({Claude::Role::Assistant,
        R"([{"type":"thinking","thinking":"hm","signature":"s"},)"
            + Assistant::Test::ToolUse("t1", "things_find", R"({"text":"mat"})") + "]"});
    pick.messages.push_back({Claude::Role::User, UserContent({{"t1", "a long result", false}},
        "(A note from the website, not from the person.) Say it.")});
    pick.messages.push_back({Claude::Role::Assistant, TextContent({"One mat."})});
    pick.messages.push_back({Claude::Role::User, UserContent({}, "Change it")});
    const Claude::MessagesRequest request = PickToolsRequest(SiteTools(), pick);
    ASSERT_EQ(request.messages.size(), 2u);
    EXPECT_EQ(TextOf(request.messages[0]),
        "<who_and_where>\nWho is asking: an admin.\n</who_and_where>\n\n"
        "<chat>\nThe person wrote: Any mats?\nThe helpdesk used things_find\n"
        "The helpdesk wrote: One mat.\nThe person wrote: Change it\n</chat>");
    EXPECT_EQ(TextOf(request.messages[1]),
        "The last thing the person wrote, to name the tools for:\nChange it");

    pick.answer = "I can't change it.";
    EXPECT_THAT(TextOf(PickToolsRequest(SiteTools(), pick).messages[0]),
        HasSubstr("<answer>\nI can't change it.\n</answer>"));
}

TEST(AssistantToolPickerTest, ALongChatLosesItsOldestLinesAndNeverTheLastWords) {
    ToolPick pick = PickFor("the first words");
    for (int i = 0; i < 5; ++i) {
        pick.messages.push_back({Claude::Role::Assistant, TextContent({std::string(5'000, 'x')})});
    }
    pick.messages.push_back({Claude::Role::User, UserContent({}, "last" + std::string(5'000, 'y'))});
    const Claude::MessagesRequest request = PickToolsRequest(SiteTools(), pick);
    EXPECT_THAT(TextOf(request.messages[0]), Not(HasSubstr("the first words")));
    EXPECT_LT(TextOf(request.messages[0]).size(), kLongestPickChat + 200);
    EXPECT_THAT(TextOf(request.messages[1]), HasSubstr("last" + std::string(5'000, 'y')));
}

// What someone wants often comes after what they pasted, and what an answer can't do
// after what it found.
TEST(AssistantToolPickerTest, TheEndOfALongMessageOrAnswerIsRead) {
    const std::string email = "From: Caleb. " + std::string(1'600, 'x');
    ToolPick pick = PickFor(email + " Is she in a class?");
    pick.messages.push_back(
        {Claude::Role::Assistant, TextContent({"Found: " + email + " Shall I add her to Saturday's class?"})});
    pick.messages.push_back({Claude::Role::User, UserContent({}, email + " Add her to Saturday's class")});
    pick.answer = "Here they are. " + std::string(8'000, 'z') + " But I can't change them." + std::string(8'000, 'z');
    const Claude::MessagesRequest request = PickToolsRequest(SiteTools(), pick);
    EXPECT_THAT(TextOf(request.messages[1]), HasSubstr(email + " Add her to Saturday's class"));
    const std::string context = TextOf(request.messages[0]);
    EXPECT_THAT(context, HasSubstr("The person wrote: From: Caleb. "));
    EXPECT_THAT(context, HasSubstr("x Is she in a class?\n"));
    EXPECT_THAT(context, HasSubstr("The helpdesk wrote: Found: From: Caleb. "));
    EXPECT_THAT(context, HasSubstr("x Shall I add her to Saturday's class?\n"));
    EXPECT_THAT(context, HasSubstr("x Add her to Saturday's class\n</chat>"));
    EXPECT_THAT(context, HasSubstr("<answer>\n" + pick.answer + "\n</answer>"));
}

TEST(AssistantToolPickerTest, WhoAndWhereHasTheTierTheDateAndThePage) {
    const int64_t noon = 1'767'297'600'000'000;  // 2026-01-01 12:00 in Los Angeles
    PageContext page;
    EXPECT_EQ(WhoAndWhereText(Tier::Visitor, noon, "America/Los_Angeles", page),
        "Who is asking: a visitor, who isn't signed in.\n" + NowText(noon, "America/Los_Angeles"));
    page.route = "reports";
    page.title = "Reports";
    page.path = "/reports";
    page.cart = {{"Mat", "", "$5"}};
    const std::string text = WhoAndWhereText(Tier::Admin, noon, "America/Los_Angeles", page);
    EXPECT_THAT(text, HasSubstr("an admin"));
    EXPECT_THAT(text, HasSubstr("It is Thursday 2026-01-01"));
    EXPECT_THAT(text, HasSubstr(R"(Page: reports, title "Reports", path "/reports")"));
    EXPECT_THAT(text, Not(HasSubstr("Mat")));
    EXPECT_THAT(WhoAndWhereText(Tier::Staff, noon, "America/Los_Angeles", page), HasSubstr("staff"));
    EXPECT_THAT(WhoAndWhereText(Tier::Member, noon, "America/Los_Angeles", page), HasSubstr("a member"));
}

TEST(AssistantToolPickerTest, TheReplysNamesAreReadHoweverTheyAreLaidOut) {
    const ToolSet tools = SiteTools();
    EXPECT_THAT(PickedTools("things_find\nthing_change", tools), ElementsAre("thing_change", "things_find"));
    EXPECT_THAT(PickedTools("1. `things_find`: finds it\r\n- **cart_add**, thing_change.", tools),
        ElementsAre("cart_add", "thing_change", "things_find"));
    for (const char* nothing : {"", "NONE", "things", "things_find_all", "I'd use the finder."}) {
        EXPECT_THAT(PickedTools(nothing, tools), IsEmpty()) << nothing;
    }
}

TEST(AssistantToolPickerTest, AToolThePersonMayNotUseIsntPickedWhenTheReplyNamesIt) {
    EXPECT_THAT(PickedTools("staff_find\nthings_find", SiteTools()), ElementsAre("things_find"));
    EXPECT_THAT(PickedTools("staff_find\nthing_change", SiteTools({"staff_access"})), ElementsAre("staff_find"));
}

TEST(AssistantToolPickerTest, TheWalkthroughsStandInPicksByTheLastWords) {
    Claude::RulesClaude standIn(R"json({"rules": [
      {"when": "mats", "steps": [{"tool": "things_find", "input": {}}, {"text": "One."}]},
      {"when": "change", "steps": [{"tool": "thing_change", "input": {}}, {"text": "Done."}]}],
    "otherwise": "Off topic."})json");
    ToolPick pick = PickFor("Any mats?");
    pick.messages.push_back({Claude::Role::Assistant, TextContent({"One."})});
    pick.messages.push_back({Claude::Role::User, UserContent({}, "Change it")});
    const Claude::SendResult sent = standIn.Send(PickToolsRequest(SiteTools(), pick));
    ASSERT_TRUE(sent.Ok());
    EXPECT_THAT(PickedTools(sent.response->text, SiteTools()), ElementsAre("thing_change"));
}

TEST(AssistantToolPickerTest, WhatTheChatLoadedIsReadBackFromItsMessages) {
    EXPECT_EQ(WithTools("", {"a", "b"}),
        R"([{"type":"tool_addition","tool":{"type":"tool_reference","name":"a"}},)"
        R"({"type":"tool_addition","tool":{"type":"tool_reference","name":"b"}}])");
    const std::string notice = WithTools(TextContent({"Noon [now]."}), {"c"});
    EXPECT_EQ(notice, R"([{"type":"text","text":"Noon [now]."},)"
                      R"({"type":"tool_addition","tool":{"type":"tool_reference","name":"c"}}])");
    EXPECT_THAT(ToolsAdded(notice), ElementsAre("c"));
    EXPECT_THAT(ToolsAdded(TextContent({"tool_addition"})), IsEmpty());

    const std::string found =
        R"([{"type":"tool_search_tool_result","tool_use_id":"s","content":{"type":"tool_search_tool_search_result",)"
        R"("tool_references":[{"type":"tool_reference","tool_name":"d"}]}}])";
    EXPECT_THAT(LoadedTools({{Claude::Role::User, WithTools("", {"typed"})}, {Claude::Role::System, notice},
                    {Claude::Role::Assistant, found}, {Claude::Role::System, WithTools("", {"a"})}}),
        ElementsAre("a", "c", "d"))
        << "only system messages load a tool";
}

TEST(AssistantToolPickerTest, AnAnswerThatSaysItCantIsKnownByItsWords) {
    for (const char* cant : {"I can't do that.", "I can\xE2\x80\x99t do that.", "Sorry, I CANNOT see it.",
             "I couldn't find Caleb.", "There's no way to move it.", "I'm not able to.",
             "The website doesn't support that.", "I wasn't able to change the mat.",
             "The website isn't able to do that.", "I am not currently able to do that.",
             "There isn't a way to move it.", "There isn't currently any way to move it.", "That is not possible.",
             "I didn't find Caleb.", "I did not find anyone called Caleb.", "I don't see a Caleb.",
             "No clients were found.", "I found nothing for Caleb.", "I have no way\nto move it.",
             "I don't have access to that.", "The website won't let me.", "I was unable to move it."}) {
        EXPECT_TRUE(SaysItCant(cant)) << cant;
    }
    for (const char* fine : {"", "We open at 9.", "You can do it on this page.", "Your cantata class is at 5.",
             "I found Caleb.", "No problem! I was able to move it.", "No, there is a way: open the page.",
             "It's not on Friday.\nYou can see it on Saturday."}) {
        EXPECT_FALSE(SaysItCant(fine)) << fine;
    }
}

}  // namespace
}  // namespace Assistant
