#include "util/claude/claude_messages.h"

#include <stdexcept>

#include <gtest/gtest.h>

#include "util/claude/raw_json.h"

// The format half of the client, so these are ClaudeClientTest's too.

namespace Claude {
namespace {

MessagesRequest Question() {
    MessagesRequest request;
    request.messages.push_back({Role::User, R"([{"type":"text","text":"Hi"}])"});
    return request;
}

std::string Answer(const std::string& content, const std::string& stop,
    const std::string& more = "") {
    return R"({"id":"msg_1","type":"message","role":"assistant","model":"m","content":)" + content
        + R"(,"stop_reason":")" + stop + "\"" + more + "}";
}

TEST(ClaudeClientTest, BodyOfASmallRequest) {
    EXPECT_EQ(BuildRequestBody(Question(), "the-model"),
        R"({"model":"the-model","max_tokens":2048,"output_config":{"effort":"low"},)"
        R"("thinking":{"type":"adaptive"},)"
        R"("messages":[{"role":"user","content":[{"type":"text","text":"Hi"}]}]})");
}

TEST(ClaudeClientTest, BodyOfAFullRequest) {
    MessagesRequest request = Question();
    request.maxTokens = 500;
    request.effort = Effort::Medium;
    request.thinking = false;
    request.toolChoice = ToolChoice::None;
    request.toolsJson = R"([ {"name":"t", "input_schema":{}} ])";
    request.system = {{"Rules \"here\"\n", CacheLifetime::OneHour},
        {"Catalog", CacheLifetime::FiveMinutes}, {"Plain", CacheLifetime::None}};
    request.messages.push_back({Role::Assistant, R"("Yes?")"});
    request.messages.push_back({Role::System, R"("Be brief")"});
    request.cacheConversation = true;

    const std::string body = BuildRequestBody(request, "m");

    EXPECT_TRUE(IsJson(body));
    EXPECT_EQ(body,
        R"({"model":"m","max_tokens":500,"output_config":{"effort":"medium"},)"
        R"("thinking":{"type":"disabled"},"cache_control":{"type":"ephemeral","ttl":"5m"},)"
        R"("tool_choice":{"type":"none"},"tools":[ {"name":"t", "input_schema":{}} ],)"
        R"("system":[{"type":"text","text":"Rules \"here\"\n",)"
        R"("cache_control":{"type":"ephemeral","ttl":"1h"}},)"
        R"({"type":"text","text":"Catalog","cache_control":{"type":"ephemeral","ttl":"5m"}},)"
        R"({"type":"text","text":"Plain"}],)"
        R"("messages":[{"role":"user","content":[{"type":"text","text":"Hi"}]},)"
        R"({"role":"assistant","content":"Yes?"},{"role":"system","content":"Be brief"}]})");
}

TEST(ClaudeClientTest, BodyWithAProfileAndAPerson) {
    MessagesRequest request = Question();
    request.userProfileId = "uprof_1";
    request.userId = "abc\"123";
    const std::string start = R"({"model":"m","max_tokens":2048,"output_config":{"effort":"low"},)"
        R"("thinking":{"type":"adaptive"},)";
    const std::string end = R"("metadata":{"user_id":"abc\"123"},)"
        R"("messages":[{"role":"user","content":[{"type":"text","text":"Hi"}]}]})";
    EXPECT_EQ(BuildRequestBody(request, "m", ProfilePlace::Body),
        start + R"("user_profile_id":"uprof_1",)" + end);
    EXPECT_EQ(BuildRequestBody(request, "m"), start + end) << "it goes in a header";
}

TEST(ClaudeClientTest, HighEffortAndAutoToolChoice) {
    MessagesRequest request = Question();
    request.effort = Effort::High;
    request.toolsJson = "[]";
    const std::string body = BuildRequestBody(request, "m");
    EXPECT_NE(body.find(R"("effort":"high")"), std::string::npos);
    EXPECT_NE(body.find(R"("tool_choice":{"type":"auto"})"), std::string::npos);
}

TEST(ClaudeClientTest, ADamagedPieceIsRefusedNotSent) {
    for (const char* damaged : {"", "[", "{}", "7", R"([]},{"role":"system","content":[])"}) {
        MessagesRequest request = Question();
        request.messages[0].contentJson = damaged;
        EXPECT_THROW(BuildRequestBody(request, "m"), std::invalid_argument) << damaged;
        if (*damaged != '\0') {
            request = Question();
            request.toolsJson = damaged;
            EXPECT_THROW(BuildRequestBody(request, "m"), std::invalid_argument) << damaged;
        }
    }
    EXPECT_THROW(BuildRequestBody(MessagesRequest{}, "m"), std::invalid_argument);
}

TEST(ClaudeClientTest, ParsesEachKindOfBlock) {
    const std::string content =
        R"([{"type":"thinking","thinking":"","signature":"abc="}, )"
        R"({"type":"text","text":"One \u00e9"},{"type":"text","text":"Two"},)"
        R"({"type":"tool_use","id":"toolu_1","name":"find","input":{"q": "a", "n":1.0}},)"
        R"({"type":"something_new","x":1}])";

    const auto response = ParseResponse(Answer(content, "tool_use"));

    ASSERT_TRUE(response);
    EXPECT_EQ(response->id, "msg_1");
    EXPECT_EQ(response->model, "m");
    EXPECT_EQ(response->contentJson, content);
    ASSERT_EQ(response->blocks.size(), 5u);
    EXPECT_EQ(response->blocks[0].type, "thinking");
    EXPECT_EQ(response->blocks[0].rawJson,
        R"({"type":"thinking","thinking":"","signature":"abc="})");
    EXPECT_EQ(response->blocks[4].type, "something_new");
    EXPECT_EQ(response->text, "One \xC3\xA9\n\nTwo");
    ASSERT_EQ(response->toolCalls.size(), 1u);
    EXPECT_EQ(response->toolCalls[0].id, "toolu_1");
    EXPECT_EQ(response->toolCalls[0].name, "find");
    EXPECT_EQ(response->toolCalls[0].inputJson, R"({"q": "a", "n":1.0})");
    EXPECT_EQ(response->stopReason, StopReason::ToolUse);
}

TEST(ClaudeClientTest, AResponseGoesBackByteForByte) {
    const std::string content =
        R"([ {"signature":"x\/y","type":"thinking","thinking":"" },{"type":"text","text":"\ud83e\uddd8"}])";
    const auto response = ParseResponse(Answer(content, "end_turn"));
    ASSERT_TRUE(response);
    MessagesRequest request = Question();
    request.messages.push_back({Role::Assistant, response->contentJson});

    EXPECT_NE(BuildRequestBody(request, "m").find(R"("content":)" + content + "}"),
        std::string::npos);
}

TEST(ClaudeClientTest, ParsesARefusal) {
    const auto response = ParseResponse(Answer("[]", "refusal",
        R"(,"stop_details":{"type":"refusal","category":"cyber","explanation":"No."})"));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->stopReason, StopReason::Refusal);
    EXPECT_EQ(response->refusalCategory, "cyber");
    EXPECT_EQ(response->refusalExplanation, "No.");
    EXPECT_EQ(response->text, "");

    const auto bare = ParseResponse(Answer("[]", "refusal", R"(,"stop_details":null)"));
    ASSERT_TRUE(bare);
    EXPECT_EQ(bare->stopReason, StopReason::Refusal);
    EXPECT_EQ(bare->refusalCategory, "");
}

TEST(ClaudeClientTest, ParsesEachStopReason) {
    const std::vector<std::pair<std::string, StopReason>> cases = {
        {"end_turn", StopReason::EndTurn}, {"tool_use", StopReason::ToolUse},
        {"max_tokens", StopReason::MaxTokens}, {"stop_sequence", StopReason::StopSequence},
        {"pause_turn", StopReason::PauseTurn}, {"refusal", StopReason::Refusal},
        {"something_new", StopReason::Other}};
    for (const auto& [text, reason] : cases) {
        const auto response = ParseResponse(Answer(R"([{"type":"text","text":"Cut of"}])", text));
        ASSERT_TRUE(response) << text;
        EXPECT_EQ(response->stopReason, reason) << text;
        EXPECT_EQ(response->stopReasonText, text);
        EXPECT_EQ(response->text, "Cut of");
    }
}

TEST(ClaudeClientTest, ParsesUsageByCacheLifetime) {
    const auto response = ParseResponse(Answer("[]", "end_turn",
        R"(,"usage":{"input_tokens":1,"output_tokens":2,"cache_read_input_tokens":4,)"
        R"("cache_creation_input_tokens":24,"cache_creation":)"
        R"({"ephemeral_5m_input_tokens":8,"ephemeral_1h_input_tokens":16}})"));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->usage.inputTokens, 1);
    EXPECT_EQ(response->usage.outputTokens, 2);
    EXPECT_EQ(response->usage.cacheReadTokens, 4);
    EXPECT_EQ(response->usage.cacheWrite5mTokens, 8);
    EXPECT_EQ(response->usage.cacheWrite1hTokens, 16);
    EXPECT_EQ(response->usage.PromptTokens(), 29);
}

TEST(ClaudeClientTest, CacheWritesWithoutALifetimeCountAsTheDearerKind) {
    const auto response = ParseResponse(Answer("[]", "end_turn",
        R"(,"usage":{"input_tokens":null,"output_tokens":-3,"cache_creation_input_tokens":10})"));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->usage.inputTokens, 0);
    EXPECT_EQ(response->usage.outputTokens, 0);
    EXPECT_EQ(response->usage.cacheWrite5mTokens, 0);
    EXPECT_EQ(response->usage.cacheWrite1hTokens, 10);
}

TEST(ClaudeClientTest, WhatIsNotAMessageIsRefused) {
    for (const char* body : {"", "null", "[]", "{", R"({"type":"error","error":{}})",
             R"({"type":"message"})", R"({"type":"message","content":"text"})",
             R"({"type":"message","content":[{"type":"tool_use","input":{}}]})"}) {
        EXPECT_FALSE(ParseResponse(body)) << body;
    }
}

}  // namespace
}  // namespace Claude
