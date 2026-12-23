#include "util/claude/claude_stand_in.h"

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
             R"({"rules":[{"when":"a","steps":[{"txt":"a"}]}],"otherwise":"x"})"}) {
        EXPECT_THROW(RulesClaude{bad}, std::runtime_error) << bad;
    }
}

// The walkthrough's questions (the plan's P7.4), with the tools answering.
TEST(ClaudeStandInTest, BuiltInRulesPlayTheWalkthrough) {
    const WednesdayNoon clock;
    const std::map<std::string, std::string> results = {
        {"services_find", R"({"rows":[{"id":5,"name":"Massage 60"}]})"},
        {"services_find_openings",
            R"({"rows":[{"provider_id":9,"provider":"Sam","start":"2026-12-29 14:00"}]})"},
        {"shop_find_products", R"({"rows":[{"id":3,"name":"Spa Pass"}]})"},
        {"account_get_weekly_plan",
            R"({"dates":[{"slot_id":4,"date":"2026-12-28","class":"Flow"}]})"},
        {"schedule_find_times", R"({"rows":[{"slot_id":6,"class":"Yin"}]})"},
        {"account_find_bookings", R"({"rows":[{"id":2,"name":"Massage 60 with Sam"}]})"}};
    struct Case {
        std::string words;
        std::vector<std::string> tools;
        std::string inText;
    };
    const std::vector<Case> cases = {
        {"Any massage openings Tuesday afternoon?",
            {"services_find", "services_find_openings", "page_open"}, "Sam"},
        {"Put a massage and a spa pass in my cart",
            {"services_find", "services_find_openings", "shop_find_products", "cart_add_items"},
            "Spa Pass"},
        {"Add a yoga class to my week", {"schedule_find_times", "plan_update"}, "Yin"},
        {"I can\xE2\x80\x99t make it Monday", {"account_get_weekly_plan", "plan_update"}, "Flow"},
        {"Cancel my booking", {"account_find_bookings", "page_open"}, "Press Cancel"},
        {"Can you do my homework?", {}, "only help with this website"}};
    for (const Case& example : cases) {
        RulesClaude claude(BuiltInRules());
        MessagesRequest request = Ask(example.words);
        std::vector<std::string> played = Play(claude, request, results);
        ASSERT_EQ(played.size(), example.tools.size() + 1) << example.words;
        EXPECT_NE(played.back().find(example.inText), std::string::npos) << played.back();
        for (size_t i = 0; i < example.tools.size(); ++i) {
            EXPECT_EQ(played[i].substr(0, played[i].find(' ')), example.tools[i]);
            EXPECT_EQ(played[i].find("{{"), std::string::npos) << played[i];
        }
    }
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
