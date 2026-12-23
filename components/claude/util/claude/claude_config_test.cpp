#include "util/claude/claude_config.h"

#include <map>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace Claude {
namespace {

using Variables = std::map<std::string, std::string>;

Util::EnvironmentReader Reader(Variables variables) {
    return [variables = std::move(variables)](const std::string& name) {
        const auto found = variables.find(name);
        return found == variables.end() ? std::nullopt : std::optional(found->second);
    };
}

ClaudeConfig Read(Variables variables) {
    return ClaudeConfig::FromEnvironment(Reader(std::move(variables)));
}

// What FromEnvironment says when it refuses; "" when it doesn't.
std::string Refusal(Variables variables) {
    try {
        Read(std::move(variables));
        return "";
    } catch (const std::runtime_error& error) {
        return error.what();
    }
}

void ExpectRefused(const std::string& name, const std::string& value, Variables others = {}) {
    others[name] = value;
    const std::string refusal = Refusal(others);
    EXPECT_EQ(refusal.rfind(name, 0), 0u) << name << "=" << value << ": '" << refusal << "'";
}

TEST(ClaudeConfigTest, NothingSetIsOffWithTheDefaults) {
    const ClaudeConfig config = Read({});
    EXPECT_EQ(config.source, Source::Off);
    EXPECT_EQ(config.region, "us-west-2");
    EXPECT_EQ(config.bedrockService, BedrockService::Runtime);
    EXPECT_EQ(config.endpoint, Endpoint::Global);
    EXPECT_EQ(config.bedrockApiKey, "");
    EXPECT_EQ(config.anthropicApiKey, "");
    EXPECT_EQ(config.workspaceId, "");
    EXPECT_EQ(config.prices, kHaiku55Prices);
    EXPECT_EQ(config.workers, 4);
    EXPECT_EQ(config.queueSize, 16);
    EXPECT_EQ(config.standIn, "rules");
}

TEST(ClaudeConfigTest, ReadsEachVariable) {
    const ClaudeConfig config = Read({
        {"HONUWARE_ASSISTANT_SOURCE", "bedrock"},
        {"HONUWARE_ASSISTANT_REGION", "us-east-1"},
        {"HONUWARE_ASSISTANT_BEDROCK_SERVICE", "mantle"},
        {"HONUWARE_ASSISTANT_ENDPOINT", "us"},
        {"HONUWARE_ASSISTANT_MODEL", "some-model"},
        {"HONUWARE_ASSISTANT_BEDROCK_API_KEY", "bedrock-key"},
        {"HONUWARE_ASSISTANT_ANTHROPIC_API_KEY", "anthropic-key"},
        {"HONUWARE_ASSISTANT_WORKSPACE_ID", "wrkspc_1"},
        {"HONUWARE_ASSISTANT_PRICES", "1,2,3,4,5"},
        {"HONUWARE_ASSISTANT_WORKERS", "8"},
        {"HONUWARE_ASSISTANT_QUEUE", "32"},
        {"HONUWARE_ASSISTANT_STAND_IN", "/tmp/rules.json"},
    });
    EXPECT_EQ(config.source, Source::Bedrock);
    EXPECT_EQ(config.region, "us-east-1");
    EXPECT_EQ(config.bedrockService, BedrockService::Mantle);
    EXPECT_EQ(config.endpoint, Endpoint::Us);
    EXPECT_EQ(config.model, "some-model");
    EXPECT_EQ(config.bedrockApiKey, "bedrock-key");
    EXPECT_EQ(config.anthropicApiKey, "anthropic-key");
    EXPECT_EQ(config.workspaceId, "wrkspc_1");
    EXPECT_EQ(config.prices.input, 1000000);
    EXPECT_EQ(config.workers, 8);
    EXPECT_EQ(config.queueSize, 32);
    EXPECT_EQ(config.standIn, "/tmp/rules.json");
}

TEST(ClaudeConfigTest, EachSourceHasItsText) {
    for (Source source : {Source::Off, Source::Bedrock, Source::ClaudePlatformAws,
             Source::ClaudeApi, Source::StandIn}) {
        const ClaudeConfig config = Read({{kSourceEnvVar, SourceText(source)},
            {"HONUWARE_ASSISTANT_ANTHROPIC_API_KEY", "k"},
            {"HONUWARE_ASSISTANT_WORKSPACE_ID", "w"}});
        EXPECT_EQ(config.source, source) << SourceText(source);
    }
}

TEST(ClaudeConfigTest, TheDefaultModelFollowsTheSource) {
    const std::string source = kSourceEnvVar;
    const std::string service = "HONUWARE_ASSISTANT_BEDROCK_SERVICE";
    const std::string endpoint = "HONUWARE_ASSISTANT_ENDPOINT";
    EXPECT_EQ(Read({{source, "bedrock"}}).model, "global.anthropic.claude-haiku-5-5");
    EXPECT_EQ(Read({{source, "bedrock"}, {endpoint, "us"}}).model,
        "us.anthropic.claude-haiku-5-5");
    EXPECT_EQ(Read({{source, "bedrock"}, {service, "mantle"}}).model,
        "anthropic.claude-haiku-5-5");
    EXPECT_EQ(Read({{source, "claude_api"}, {"HONUWARE_ASSISTANT_ANTHROPIC_API_KEY", "k"}}).model,
        "claude-haiku-5-5");
    EXPECT_EQ(
        Read({{source, "claude_platform_aws"}, {"HONUWARE_ASSISTANT_WORKSPACE_ID", "w"}}).model,
        "claude-haiku-5-5");
}

TEST(ClaudeConfigTest, UsOnlyRequestsCostMoreUnlessPricesAreGiven) {
    const Variables us = {{kSourceEnvVar, "bedrock"}, {"HONUWARE_ASSISTANT_ENDPOINT", "us"}};
    EXPECT_EQ(Read(us).prices, kHaiku55UsPrices);
    Variables priced = us;
    priced["HONUWARE_ASSISTANT_PRICES"] = "1,1,1,1,1";
    EXPECT_EQ(Read(priced).prices.output, 1000000);
}

TEST(ClaudeConfigTest, RefusesBadValues) {
    ExpectRefused(kSourceEnvVar, "Bedrock");
    ExpectRefused("HONUWARE_ASSISTANT_REGION", "us-west-2.example.com/");
    ExpectRefused("HONUWARE_ASSISTANT_BEDROCK_SERVICE", "fast");
    ExpectRefused("HONUWARE_ASSISTANT_ENDPOINT", "eu");
    ExpectRefused("HONUWARE_ASSISTANT_PRICES", "cheap");
    for (const char* bad : {"0", "-1", "four", "65", "99999", "4.5", " 4"}) {
        ExpectRefused("HONUWARE_ASSISTANT_WORKERS", bad);
    }
    ExpectRefused("HONUWARE_ASSISTANT_QUEUE", "1001");
}

TEST(ClaudeConfigTest, RefusesAKeyThatCannotGoInAHeaderWithoutRepeatingIt) {
    for (const char* name : {"HONUWARE_ASSISTANT_BEDROCK_API_KEY",
             "HONUWARE_ASSISTANT_ANTHROPIC_API_KEY", "HONUWARE_ASSISTANT_WORKSPACE_ID"}) {
        ExpectRefused(name, "sk-value\nx-other: 1");
        EXPECT_EQ(Refusal({{name, "sk-value two"}}).find("sk-value"), std::string::npos);
    }
}

TEST(ClaudeConfigTest, RefusesASourceWithoutWhatItNeeds) {
    EXPECT_EQ(Refusal({{kSourceEnvVar, "claude_api"}})
                  .rfind("HONUWARE_ASSISTANT_ANTHROPIC_API_KEY", 0), 0u);
    EXPECT_EQ(Refusal({{kSourceEnvVar, "claude_platform_aws"}})
                  .rfind("HONUWARE_ASSISTANT_WORKSPACE_ID", 0), 0u);
}

TEST(ClaudeConfigTest, RefusesUsOnlyWhereItCannotBeKept) {
    const std::string name = "HONUWARE_ASSISTANT_ENDPOINT";
    ExpectRefused(name, "us",
        {{kSourceEnvVar, "claude_api"}, {"HONUWARE_ASSISTANT_ANTHROPIC_API_KEY", "k"}});
    ExpectRefused(name, "us",
        {{kSourceEnvVar, "claude_platform_aws"}, {"HONUWARE_ASSISTANT_WORKSPACE_ID", "w"}});
    ExpectRefused(name, "us",
        {{kSourceEnvVar, "bedrock"}, {"HONUWARE_ASSISTANT_BEDROCK_SERVICE", "mantle"}});
}

// On the runtime address the model ID's prefix says where a request may go.
TEST(ClaudeConfigTest, UsOnlyRefusesAModelIdThatMayLeaveTheUs) {
    const std::string name = "HONUWARE_ASSISTANT_ENDPOINT";
    const std::string model = "HONUWARE_ASSISTANT_MODEL";
    for (const char* elsewhere : {"global.anthropic.claude-haiku-5-5",
             "eu.anthropic.claude-haiku-5-5", "anthropic.claude-haiku-5-5", "us"}) {
        ExpectRefused(name, "us", {{kSourceEnvVar, "bedrock"}, {model, elsewhere}});
        // Naming the default address changes nothing.
        ExpectRefused(name, "us",
            {{kSourceEnvVar, "bedrock"}, {"HONUWARE_ASSISTANT_BEDROCK_SERVICE", "runtime"},
                {model, elsewhere}});
        // Without the promise, any model will do.
        EXPECT_EQ(Read({{kSourceEnvVar, "bedrock"}, {model, elsewhere}}).model, elsewhere);
    }
    const ClaudeConfig config = Read({{kSourceEnvVar, "bedrock"}, {name, "us"},
        {model, "us.anthropic.claude-sonnet-5-6"}});
    EXPECT_EQ(config.model, "us.anthropic.claude-sonnet-5-6");
    EXPECT_EQ(config.endpoint, Endpoint::Us);
}

TEST(ClaudeConfigTest, ProductionRefusesTheStandIn) {
    const auto standIn = Reader({{kSourceEnvVar, "stand_in"}});
    try {
        RefuseStandInInProduction(true, standIn);
        FAIL() << "expected a refusal";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find(kSourceEnvVar), std::string::npos);
    }
    EXPECT_NO_THROW(RefuseStandInInProduction(false, standIn));
    EXPECT_NO_THROW(RefuseStandInInProduction(true, Reader({})));
    EXPECT_NO_THROW(RefuseStandInInProduction(true, Reader({{kSourceEnvVar, "bedrock"}})));
}

}  // namespace
}  // namespace Claude
