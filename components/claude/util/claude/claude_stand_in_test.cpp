#include "util/claude/claude_stand_in.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>

#include <gtest/gtest.h>

#include "util/claude/raw_json.h"
#include "util/clock.h"

namespace Claude {
namespace {

MessagesRequest Ask(const std::string& words) {
    MessagesRequest request;
    request.messages.push_back(
        {Role::User, R"([{"type":"text","text":)" + JsonString(words) + "}]"});
    return request;
}

// Adds the reply and, for each tool it called, that tool's result.
void Continue(MessagesRequest& request, const Response& reply, const std::string& result,
    bool isError = false) {
    request.messages.push_back({Role::Assistant, reply.contentJson});
    std::string blocks;
    for (const ToolCall& call : reply.toolCalls) {
        blocks += (blocks.empty() ? "" : ",");
        blocks += R"({"type":"tool_result","tool_use_id":)" + JsonString(call.id)
            + R"(,"content":)" + JsonString(result)
            + (isError ? R"(,"is_error":true})" : "}");
    }
    request.messages.push_back({Role::User, "[" + blocks + "]"});
}

// Runs a whole turn against canned tool results and gives the tools called, with
// their input, then the text.
std::vector<std::string> Play(ClaudeClient& client, MessagesRequest& request,
    const std::map<std::string, std::string>& results) {
    std::vector<std::string> played;
    for (int step = 0; step < 10; ++step) {
        const SendResult sent = client.Send(request);
        if (!sent.Ok()) {
            played.push_back("failed: " + sent.error);
            return played;
        }
        if (sent.response->stopReason != StopReason::ToolUse) {
            played.push_back(sent.response->text);
            return played;
        }
        const ToolCall& call = sent.response->toolCalls.at(0);
        played.push_back(call.name + " " + call.inputJson);
        const auto result = results.find(call.name);
        Continue(request, *sent.response, result == results.end() ? "{}" : result->second);
    }
    return played;
}

// The clock at noon UTC on Wednesday, December 23, 2026.
class WednesdayNoon {
public:
    WednesdayNoon() : before_(Util::TestClockOffsetUs()) {
        const int64_t noon = Util::ParseIso8601Us("2026-12-23T12:00:00Z").value();
        Util::SetTestClockOffsetUs(noon - Util::SystemClockUs());
    }
    ~WednesdayNoon() { Util::SetTestClockOffsetUs(before_); }

private:
    const int64_t before_;
};

// The scripted one.

TEST(ClaudeStandInTest, ScriptedPlaysATwoStepToolLoop) {
    ScriptedClaude claude;
    claude.QueueToolUse("toolu_1", "find", R"({"q":"yoga"})");
    claude.QueueText("Found it.");
    MessagesRequest request = Ask("Find yoga");

    const std::vector<std::string> played = Play(claude, request, {{"find", R"({"rows":[]})"}});

    EXPECT_EQ(played, (std::vector<std::string>{R"(find {"q":"yoga"})", "Found it."}));
    EXPECT_EQ(claude.RepliesLeft(), 0u);
    const std::vector<MessagesRequest> requests = claude.GetRequests();
    ASSERT_EQ(requests.size(), 2u);
    EXPECT_EQ(requests[0].messages.size(), 1u);
    ASSERT_EQ(requests[1].messages.size(), 3u);
    EXPECT_NE(requests[1].messages[2].contentJson.find("toolu_1"), std::string::npos);
}

TEST(ClaudeStandInTest, ScriptedPlaysBlocksResponsesAndFailures) {
    ScriptedClaude claude;
    claude.QueueBlocks(R"([{"type":"text","text":"Cut"}])", "max_tokens");
    claude.QueueResponse(R"({"type":"message","content":[],"stop_reason":"refusal"})");
    claude.QueueFailure(Failure::Overloaded, 529);

    EXPECT_EQ(claude.Send(Ask("a")).response.value().stopReason, StopReason::MaxTokens);
    EXPECT_EQ(claude.Send(Ask("b")).response.value().stopReason, StopReason::Refusal);
    const SendResult failed = claude.Send(Ask("c"));
    EXPECT_FALSE(failed.Ok());
    EXPECT_EQ(failed.failure, Failure::Overloaded);
    EXPECT_EQ(failed.statusCode, 529);
    EXPECT_EQ(claude.Send(Ask("d")).failure, Failure::BadResponse);  // nothing left
    EXPECT_EQ(claude.GetRequests().size(), 4u);
}

TEST(ClaudeStandInTest, ScriptedHasToolSearchUnlessToldOtherwise) {
    ScriptedClaude claude;
    EXPECT_TRUE(claude.OffersToolSearch());
    EXPECT_TRUE(claude.OffersToolChanges());
    claude.SetOffersToolChanges(false);
    EXPECT_FALSE(claude.OffersToolChanges());
    EXPECT_TRUE(claude.OffersToolSearch());
    claude.SetOffersToolChanges(true);
    claude.SetOffersToolSearch(false);
    EXPECT_FALSE(claude.OffersToolSearch());
    EXPECT_FALSE(claude.OffersToolChanges());
}

TEST(ClaudeStandInTest, ScriptedRefusesAResponseTheApiWouldNotSend) {
    ScriptedClaude claude;
    EXPECT_THROW(claude.QueueResponse("{}"), std::invalid_argument);
    EXPECT_THROW(claude.QueueToolUse("t", "find", "{"), std::invalid_argument);
    EXPECT_EQ(claude.RepliesLeft(), 0u);
}

// The rules.

constexpr const char* kRules = R"json({"rules": [
  {"when": "find (\\w+)", "steps": [
    {"tool": "find", "input": {"text": "{{match.1}}", "day": "{{date.tuesday}}", "max": 3}},
    {"tool": "open", "input": {"ids": ["{{find.rows.1.id}}"], "label": "No. {{find.rows.1.id}}"}},
    {"text": "Opened {{find.rows.1.name}} for {{date.today}}, {{date.tomorrow}}."}]},
  {"when": "missing", "steps": [{"text": "{{find.rows.0.id}}"}]},
  {"when": "find", "steps": [{"text": "second rule"}]}],
"otherwise": "Off topic."})json";

const std::map<std::string, std::string> kFound = {
    {"find", R"({"rows":[{"id":7,"name":"A"},{"id":8,"name":"B"}]})"}};

TEST(ClaudeStandInTest, RulesPlayATwoStepToolLoop) {
    const WednesdayNoon clock;
    RulesClaude claude(kRules);
    MessagesRequest request = Ask("Please FIND yoga");

    EXPECT_EQ(Play(claude, request, kFound),
        (std::vector<std::string>{
            R"(find {"day":"2026-12-29","max":3,"text":"yoga"})",
            R"(open {"ids":[8],"label":"No. 8"})",
            "Opened B for 2026-12-23, 2026-12-24."}));
}

TEST(ClaudeStandInTest, RulesSearchForADeferredToolBeforeCallingItTheFirstTime) {
    RulesClaude claude(R"json({"rules": [
      {"when": "twice", "steps": [
        {"tool": "find", "input": {}}, {"tool": "open", "input": {}},
        {"tool": "open", "input": {}}, {"text": "Done."}]}],
    "otherwise": "Off topic."})json");
    MessagesRequest request = Ask("twice");
    request.toolsJson =
        R"([{"type":"tool_search_tool_bm25_20251119","name":"tool_search_tool_bm25"},)"
        R"({"name":"find","description":"d","input_schema":{"type":"object"}},)"
        R"({"name":"open","description":"d","input_schema":{"type":"object"},"defer_loading":true}])";

    // A loaded tool is called outright.
    const Response first = claude.Send(request).response.value();
    EXPECT_EQ(first.toolSearches, 0);
    ASSERT_EQ(first.blocks.size(), 1u);
    Continue(request, first, "{}");

    // A deferred one is found first, in the blocks the API sends.
    const Response second = claude.Send(request).response.value();
    EXPECT_EQ(second.stopReason, StopReason::ToolUse);
    ASSERT_EQ(second.blocks.size(), 3u);
    EXPECT_EQ(second.blocks[0].type, "server_tool_use");
    EXPECT_EQ(second.blocks[1].type, "tool_search_tool_result");
    EXPECT_EQ(second.toolSearches, 1);
    EXPECT_EQ(second.toolsFound, (std::vector<std::string>{"open"}));
    ASSERT_EQ(second.toolCalls.size(), 1u);
    EXPECT_EQ(second.toolCalls[0].name, "open");
    EXPECT_EQ(StringFromJson(RawMember(second.blocks[1].rawJson, "tool_use_id").value()),
        StringFromJson(RawMember(second.blocks[0].rawJson, "id").value()));
    Continue(request, second, "{}");

    // Once found it stays loaded.
    const Response third = claude.Send(request).response.value();
    EXPECT_EQ(third.toolSearches, 0);
    ASSERT_EQ(third.toolCalls.size(), 1u);
    EXPECT_EQ(third.toolCalls[0].name, "open");
    Continue(request, third, "{}");
    EXPECT_EQ(claude.Send(request).response.value().text, "Done.");
}

TEST(ClaudeStandInTest, RulesCallAToolASystemMessageLoadedWithoutASearch) {
    RulesClaude claude(R"json({"rules": [
      {"when": "open", "steps": [{"tool": "open", "input": {}}, {"text": "Done."}]}],
    "otherwise": "Off topic."})json");
    MessagesRequest request = Ask("open");
    request.toolsJson =
        R"([{"type":"tool_search_tool_bm25_20251119","name":"tool_search_tool_bm25"},)"
        R"({"name":"open","description":"d","input_schema":{"type":"object"},"defer_loading":true}])";
    const auto add = [&](const std::string& tool) {
        request.messages.push_back({Role::System,
            R"([{"type":"text","text":"Noon."},{"type":"tool_addition","tool":{"type":"tool_reference","name":")"
                + tool + R"("}}])"});
    };
    add("another");
    EXPECT_EQ(claude.Send(request).response.value().toolSearches, 1);
    request.messages.pop_back();
    add("open");
    const Response reply = claude.Send(request).response.value();
    EXPECT_EQ(reply.toolSearches, 0);
    ASSERT_EQ(reply.toolCalls.size(), 1u);
    EXPECT_EQ(reply.toolCalls[0].name, "open");
}

TEST(ClaudeStandInTest, RulesNameTheirToolsToARequestThatHasNone) {
    RulesClaude claude(kRules);
    MessagesRequest request = Ask("find yoga");
    request.system = {{"Name the tools.", CacheLifetime::None}};
    const Response names = claude.Send(request).response.value();
    EXPECT_EQ(names.text, "find\nopen");
    EXPECT_EQ(names.stopReason, StopReason::EndTurn);
    EXPECT_TRUE(names.toolCalls.empty());
    request.messages = Ask("hello").messages;
    EXPECT_EQ(claude.Send(request).response.value().text, "Off topic.");
}

TEST(ClaudeStandInTest, RulesAnswerTheSameEveryRun) {
    const WednesdayNoon clock;
    MessagesRequest first = Ask("find yoga");
    MessagesRequest second = Ask("find yoga");
    RulesClaude one(kRules);
    RulesClaude two(kRules);
    EXPECT_EQ(Play(one, first, kFound), Play(two, second, kFound));
    ASSERT_EQ(first.messages.size(), second.messages.size());
    for (size_t i = 0; i < first.messages.size(); ++i) {
        EXPECT_EQ(first.messages[i].contentJson, second.messages[i].contentJson);
    }
    // Two calls in one conversation have different IDs.
    EXPECT_NE(RawMember((*RawElements(first.messages[1].contentJson))[0], "id"),
        RawMember((*RawElements(first.messages[3].contentJson))[0], "id"));
    const Usage usage = one.Send(first).response.value().usage;
    EXPECT_GT(usage.inputTokens, 0);
    EXPECT_GT(usage.outputTokens, 0);
}

TEST(ClaudeStandInTest, RulesStartOverWhenThePersonSpeaksAgain) {
    RulesClaude claude(kRules);
    MessagesRequest request = Ask("find yoga");
    Play(claude, request, kFound);
    request.messages.push_back({Role::Assistant, R"("Opened.")"});
    request.messages.push_back({Role::User, R"("find massage")"});
    request.messages.push_back({Role::System, R"("The page is /shop")"});

    const SendResult sent = claude.Send(request);

    ASSERT_EQ(sent.response.value().toolCalls.size(), 1u);
    EXPECT_NE(sent.response->toolCalls[0].inputJson.find("massage"), std::string::npos);

    // And an earlier turn's results are gone.
    request.messages.push_back({Role::Assistant, R"("Hm.")"});
    request.messages.push_back({Role::User, R"("missing")"});
    EXPECT_NE(claude.Send(request).response.value().text.find("find.rows.0.id"),
        std::string::npos);
}

TEST(ClaudeStandInTest, RulesSayNothingBesideACall) {
    // Words beside calls can bring back a note after the results, which would
    // read here as the person speaking again.
    RulesClaude claude(kRules);
    const SendResult sent = claude.Send(Ask("find yoga"));
    ASSERT_EQ(sent.response.value().toolCalls.size(), 1u);
    EXPECT_EQ(sent.response->text, "");
}

TEST(ClaudeStandInTest, RulesEndTheTurnWhenAToolSaysNo) {
    RulesClaude claude(kRules);
    MessagesRequest refused = Ask("find yoga");
    Continue(refused, claude.Send(refused).response.value(),
        R"({"refused":"signed_out","message":"Please sign in."})");
    EXPECT_EQ(claude.Send(refused).response.value().text, "Please sign in.");
    EXPECT_EQ(claude.Send(refused).response.value().stopReason, StopReason::EndTurn);

    MessagesRequest broken = Ask("find yoga");
    Continue(broken, claude.Send(broken).response.value(), "It broke", true);
    EXPECT_EQ(claude.Send(broken).response.value().text, "It broke");
}

TEST(ClaudeStandInTest, RulesSayWhichValueIsMissing) {
    RulesClaude claude(kRules);
    MessagesRequest request = Ask("find yoga");
    const std::vector<std::string> played = Play(claude, request, {{"find", R"({"rows":[]})"}});
    ASSERT_EQ(played.size(), 2u);
    EXPECT_NE(played[1].find("find.rows.1.id"), std::string::npos) << played[1];
}

TEST(ClaudeStandInTest, RulesAnswerAnythingElseTheSameWay) {
    RulesClaude claude(kRules);
    EXPECT_EQ(claude.Send(Ask("What is 2 + 2?")).response.value().text, "Off topic.");
    // Very long words are cut before matching, not handed whole to the pattern.
    EXPECT_EQ(claude.Send(Ask(std::string(200000, 'a') + " find x")).response.value().text,
        "Off topic.");
}

TEST(ClaudeStandInTest, RulesRefuseARequestTheApiCouldNotTake) {
    RulesClaude claude(kRules);
    EXPECT_EQ(claude.Send(MessagesRequest{}).failure, Failure::InvalidRequest);
}

TEST(ClaudeStandInTest, RefusesRulesItCannotPlay) {
    for (const char* bad : {
             "", "[]", "{}", R"({"rules":[]})", R"({"otherwise":"x"})",
             R"({"rules":[],"otherwise":"x","extra":1})",
             R"({"rules":[{"steps":[{"text":"a"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"(","steps":[{"text":"a"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"tool":"t"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"text":"a"},{"text":"b"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"tool":"t","input":3},{"text":"b"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"txt":"a"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"text":"a","as":"b"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"tool":"t","as":"","input":{}},{"text":"b"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"tool":"t","as":"b.c","input":{}},{"text":"b"}]}],"otherwise":"x"})",
             R"({"rules":[{"when":"a","steps":[{"tool":"t","as":"date","input":{}},{"text":"b"}]}],"otherwise":"x"})"}) {
        EXPECT_THROW(RulesClaude{bad}, std::runtime_error) << bad;
    }
}

// One tool called twice: each step's "as" keeps its own result, and the tool's
// name is the latest.
TEST(ClaudeStandInTest, RulesNameTheResultOfAStep) {
    RulesClaude claude(R"json({"rules": [{"when": "both", "steps": [
        {"tool": "find", "as": "first", "input": {"text": "a"}},
        {"tool": "find", "as": "second", "input": {"after": "{{first.id}}"}},
        {"tool": "open", "input": {"ids": ["{{first.id}}", "{{second.id}}", "{{find.id}}"]}},
        {"text": "{{first.id}} and {{second.id}}"}]}], "otherwise": "x"})json");
    MessagesRequest request = Ask("both");
    Continue(request, claude.Send(request).response.value(), R"({"id":1})");
    const Response second = claude.Send(request).response.value();
    EXPECT_EQ(second.toolCalls.at(0).inputJson, R"({"after":1})");
    Continue(request, second, R"({"id":2})");
    const Response open = claude.Send(request).response.value();
    EXPECT_EQ(open.toolCalls.at(0).inputJson, R"({"ids":[1,2,2]})");
    Continue(request, open, "{}");
    EXPECT_EQ(claude.Send(request).response.value().text, "1 and 2");

    // They're the turn's own, like the tools' names.
    request.messages.push_back({Role::Assistant, R"("Done.")"});
    request.messages.push_back({Role::User, R"("both")"});
    EXPECT_EQ(claude.Send(request).response.value().toolCalls.at(0).inputJson, R"({"text":"a"})");
}

TEST(ClaudeStandInTest, RulesGiveANumberAsTextWhenAsked) {
    RulesClaude claude(R"json({"rules": [{"when": "go (\\w+)", "steps": [
        {"tool": "find", "input": {}},
        {"tool": "open", "input": {"id": "{{find.id}}", "value": "{{text.find.id}}", "word": "{{text.match.1}}"}},
        {"text": "{{text.find.missing}}"}]}], "otherwise": "x"})json");
    MessagesRequest request = Ask("go home");
    const std::vector<std::string> played = Play(claude, request, {{"find", R"({"id":5})"}});
    ASSERT_EQ(played.size(), 3u);
    EXPECT_EQ(played[1], R"(open {"id":5,"value":"5","word":"home"})");
    EXPECT_NE(played[2].find("find.missing"), std::string::npos) << played[2];
}

TEST(ClaudeStandInTest, RulesTakeTheFirstPlaceholderWithAValue) {
    RulesClaude claude(R"json({"rules": [{"when": "go", "steps": [
        {"tool": "find", "input": {}},
        {"tool": "open", "input": {"id": "{{find.id|find.other}}"}},
        {"text": "It said {{find.a|find.b}}."}]}], "otherwise": "x"})json");
    const auto play = [&](const std::string& found) {
        MessagesRequest request = Ask("go");
        return Play(claude, request, {{"find", found}});
    };
    using Played = std::vector<std::string>;
    EXPECT_EQ(play(R"({"id":1,"other":2,"a":"A","b":"B"})"),
        (Played{"find {}", R"(open {"id":1})", "It said A."}));
    EXPECT_EQ(play(R"({"other":2,"b":"B"})"),
        (Played{"find {}", R"(open {"id":2})", "It said B."}));
    EXPECT_EQ(play(R"({"id":1})").back(),
        "The stand-in model found no value for find.a|find.b.");
}

TEST(ClaudeStandInTest, RulesEndTheTurnWhenThePersonCancelsTheCard) {
    RulesClaude claude(kRules);
    MessagesRequest request = Ask("find yoga");
    Continue(request, claude.Send(request).response.value(),
        R"({"cancelled":true,"message":"Nothing was changed."})");
    EXPECT_EQ(claude.Send(request).response.value().text, "Nothing was changed.");

    // A class that is cancelled is something found, not a no.
    MessagesRequest found = Ask("find yoga");
    Continue(found, claude.Send(found).response.value(),
        R"({"cancelled":false,"rows":[{"id":7},{"id":8}]})");
    EXPECT_EQ(claude.Send(found).response.value().stopReason, StopReason::ToolUse);
}

// What knottyyoga's tools (its endpoints/assistant_tools) answer, field for field.
const std::map<std::string, std::string> kSiteResults = {
    {"services_find", R"({"services":[{"product_id":5,"name":"Massage",
        "lengths":[{"variant_id":51,"name":"60 Min","minutes":60,"price":"90.00 USD","price_cents":9000}],
        "needs_a_provider":true,"providers":[{"provider_person_id":9,"name":"Caleb MT"}]}]})"},
    {"services_find_openings", R"({"openings":[{"facility_id":2,
        "lengths":[{"variant_id":51,"name":"60 Min","price":"90.00 USD","price_cents":9000}],
        "when":"Tue Dec 29, 2:00 PM","date":"2026-12-29","time":"14:00","location":"Studio",
        "provider_person_id":9,"provider":"Caleb MT"}]})"},
    {"page_open", R"({"done":"The browser is opening the page."})"},
    {"account_get_weekly_plan", R"({"weekly":[{"class_schedule_slot_id":4,"class_id":1,
        "class_name":"Flow","every":"Monday at 5:30 PM"}],
        "next_four_weeks":{"dates":[{"class_schedule_slot_id":4,"class_name":"Flow",
        "when":"Mon Dec 28, 5:30 PM","date":"2026-12-28","time":"17:30","status":"going"}]}})"},
    {"account_find_bookings", R"({"bookings":[{"booking_id":21,"name":"Massage","type":"service",
        "status":"confirmed","when":"Tue Dec 29, 2:00 PM","date":"2026-12-29","time":"14:00"}],
        "weekly_bookings":{"bookings":[]},"room_rentals":{"rentals":[]}})"},
    {"schedule_find_times", R"({"times":[{"name":"Yin","kind":"class",
        "state":"included: no booking needed","when":"Thu Dec 24, 9:00 AM","date":"2026-12-24",
        "time":"09:00","class_id":3,"class_schedule_slot_id":6}]})"},
    {"plan_update", R"({"done":"The plan is changed."})"}};

// The walkthrough's questions (the plan's P7.4): each tool's whole input, which
// its schema takes only with every field there and none besides.
TEST(ClaudeStandInTest, BuiltInRulesPlayTheWalkthrough) {
    const WednesdayNoon clock;
    const std::vector<std::pair<std::string, std::vector<std::string>>> cases = {
        {"Any massage openings Tuesday afternoon?",
            {R"(services_find {"provider":"","text":"massage"})",
                R"(services_find_openings {"days":[],"facility_id":0,"from_date":"2026-12-29","product_id":5,"provider_person_id":0,"time_of_day":"afternoon","to_date":"2026-12-29","variant_id":0})",
                R"(page_open {"params":[{"name":"productId","value":"5"},{"name":"provider","value":"9"},{"name":"date","value":"2026-12-29"}],"route":"service_booking"})",
                "Here are Tuesday's openings for Massage with Caleb MT. Pick a time on this page."}},
        {"Add a yoga class to my week",
            {R"(schedule_find_times {"class_id":0,"days":[],"facility_id":0,"from_date":"2026-12-24","instructor":"","kinds":["class"],"only_bookable":true,"only_mine":false,"time_of_day":"any","to_date":"2026-12-29"})",
                R"(plan_update {"action":"add_weekly","class_schedule_slot_id":6,"date":"","note":"","with_linked_classes":false})",
                "Yin: The plan is changed."}},
        {"I can\xE2\x80\x99t make it Monday",
            {"account_get_weekly_plan {}",
                R"(plan_update {"action":"not_going","class_schedule_slot_id":4,"date":"2026-12-28","note":"","with_linked_classes":false})",
                "Flow on Mon Dec 28, 5:30 PM: The plan is changed."}},
        {"Cancel my booking",
            {R"(account_find_bookings {"booking_id":0,"status":"upcoming","type":"any"})",
                R"(page_open {"params":[{"name":"booking","value":"21"}],"route":"my_bookings"})",
                "Here's Massage. The page shows what you'd get back. Press Cancel there if you want to go ahead."}},
        {"Can you do my homework?",
            {"I can only help with this website and what you can do on it."}}};
    for (const auto& [words, expected] : cases) {
        RulesClaude claude(BuiltInRules());
        MessagesRequest request = Ask(words);
        EXPECT_EQ(Play(claude, request, kSiteResults), expected) << words;
    }
}

// plan_update answers without a "done" when there's nothing to change, and when
// another class on the plan is linked to this one.
TEST(ClaudeStandInTest, BuiltInRulesSayWhatThePlanAnsweredWhenNothingChanged) {
    const WednesdayNoon clock;
    const std::vector<std::array<std::string, 3>> cases = {
        {"Add a yoga class to my week", R"({"already":"It's on their weekly plan."})",
            "Yin: It's on their weekly plan."},
        {"Add a yoga class to my week",
            R"({"changed":false,"question":"This class needs Flow, Mondays at 5:30 PM too. Add both?",
                "if_yes":"Call plan_update again with with_linked_classes true."})",
            "Yin: This class needs Flow, Mondays at 5:30 PM too. Add both?"},
        {"I can't make it Monday",
            R"({"changed":false,"question":"These need this class: Yin, Thursdays at 9:00 AM. Change them too?",
                "if_yes":"Call plan_update again with with_linked_classes true."})",
            "Flow on Mon Dec 28, 5:30 PM: These need this class: Yin, Thursdays at 9:00 AM. Change them too?"}};
    for (const auto& [words, answer, expected] : cases) {
        RulesClaude claude(BuiltInRules());
        std::map<std::string, std::string> results = kSiteResults;
        results["plan_update"] = answer;
        MessagesRequest request = Ask(words);
        const std::vector<std::string> played = Play(claude, request, results);
        ASSERT_EQ(played.size(), 3u) << words;
        EXPECT_EQ(played.back(), expected);
    }
}

// Spa time is a service like the massage, so the same two tools find both.
TEST(ClaudeStandInTest, BuiltInRulesPutAMassageAndSpaTimeInTheCart) {
    const WednesdayNoon clock;
    RulesClaude claude(BuiltInRules());
    MessagesRequest request = Ask("Book a massage and spa time");
    const auto next = [&] { return claude.Send(request).response.value(); };
    const auto call = [](const Response& reply) {
        return reply.toolCalls.at(0).name + " " + reply.toolCalls.at(0).inputJson;
    };
    Continue(request, next(), kSiteResults.at("services_find"));
    Continue(request, next(), kSiteResults.at("services_find_openings"));
    const Response findSpa = next();
    EXPECT_EQ(call(findSpa), R"(services_find {"provider":"","text":"spa"})");
    Continue(request, findSpa, R"({"services":[{"product_id":7,"name":"Spa Time","lengths":[],"needs_a_provider":false}]})");
    const Response spaTimes = next();
    EXPECT_EQ(call(spaTimes),
        R"(services_find_openings {"days":[],"facility_id":0,"from_date":"2026-12-30","product_id":7,"provider_person_id":0,"time_of_day":"any","to_date":"2026-12-30","variant_id":0})");
    // A service in a room of its own: its openings name no provider.
    Continue(request, spaTimes, R"({"openings":[{"facility_id":3,"lengths":[{"variant_id":71,"name":"90 Min"}],
        "when":"Wed Dec 30, 9:00 AM","date":"2026-12-30","time":"09:00"}]})");
    const Response cart = next();
    EXPECT_EQ(call(cart), R"(cart_add_items {"items":[)"
        R"({"date":"2026-12-29","facility_id":2,"id":5,"provider_person_id":9,"quantity":1,"time":"14:00","type":"service","variant_id":51},)"
        R"({"date":"2026-12-30","facility_id":3,"id":7,"provider_person_id":0,"quantity":1,"time":"09:00","type":"service","variant_id":71}]})");
    Continue(request, cart, R"({"in_cart":[],"note":"The cart page is opening."})");
    EXPECT_EQ(next().text,
        "I've put Massage and Spa Time in your cart. Nothing is booked until you pay.");
}

TEST(ClaudeStandInTest, TheSettingIsTheBuiltInRulesOrAFile) {
    EXPECT_NE(MakeStandInFromSetting("rules"), nullptr);

    const std::string path =
        (std::filesystem::temp_directory_path() / "claude_stand_in_test_rules.json").string();
    std::ofstream(path) << R"({"rules":[],"otherwise":"From the file."})";
    EXPECT_EQ(MakeStandInFromSetting(path)->Send(Ask("Hi")).response.value().text,
        "From the file.");

    std::ofstream(path) << "not json";
    for (const std::string& bad : {path, path + ".missing"}) {
        try {
            MakeStandInFromSetting(bad);
            ADD_FAILURE() << "took " << bad;
        } catch (const std::runtime_error& error) {
            const std::string message = error.what();
            EXPECT_NE(message.find("HONUWARE_ASSISTANT_STAND_IN"), std::string::npos) << message;
            EXPECT_NE(message.find(bad), std::string::npos) << message;
        }
    }
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace Claude
