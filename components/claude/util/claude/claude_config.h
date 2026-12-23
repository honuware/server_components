#pragma once

#include <string>

#include "util/claude/claude_prices.h"
#include "util/env.h"

namespace Claude {

// Where requests go (HONUWARE_ASSISTANT_SOURCE).
enum class Source {
    Off,                // "off": no assistant on this server
    Bedrock,            // "bedrock": Amazon Bedrock
    ClaudePlatformAws,  // "claude_platform_aws": Anthropic's servers, billed by AWS
    ClaudeApi,          // "claude_api": the Claude API
    StandIn,            // "stand_in": a stand-in model, for tests and walkthroughs
};

// Which of Bedrock's two addresses (HONUWARE_ASSISTANT_BEDROCK_SERVICE).
enum class BedrockService { Runtime, Mantle };

// Where Bedrock may process a request (HONUWARE_ASSISTANT_ENDPOINT).
enum class Endpoint { Global, Us };

constexpr const char* kSourceEnvVar = "HONUWARE_ASSISTANT_SOURCE";

// The text HONUWARE_ASSISTANT_SOURCE uses for `source`.
const char* SourceText(Source source);

// How this server reaches Claude: one per deployment, from its environment.
// CLAUDE.md's environment-variable table describes each variable.
struct ClaudeConfig {
    Source source = Source::Off;
    std::string region = "us-west-2";
    BedrockService bedrockService = BedrockService::Runtime;
    Endpoint endpoint = Endpoint::Global;
    std::string model;
    // Secrets: never log them.
    std::string bedrockApiKey;    // optional: signed with AWS credentials without it
    std::string anthropicApiKey;  // claude_api
    std::string workspaceId;  // claude_platform_aws
    PriceTable prices = kHaiku55Prices;
    int workers = 4;   // threads that run assistant turns
    int queueSize = 16;  // turns that may wait for one
    std::string standIn = "rules";  // or the path of a file (claude_stand_in.h)

    // Reads the HONUWARE_ASSISTANT_* variables. Throws std::runtime_error naming
    // the variable when one is wrong, or when the source needs one that isn't
    // set, so a mistake stops the server at start-up. The message never holds a
    // key.
    static ClaudeConfig FromEnvironment(
        const Util::EnvironmentReader& environment = Util::ProcessEnvironment());
};

// Throws std::runtime_error when productionMode is true and the source is
// stand_in: members would get made-up answers. ServerConfig::
// ValidateProdEnvironment calls it.
void RefuseStandInInProduction(bool productionMode,
    const Util::EnvironmentReader& environment = Util::ProcessEnvironment());

}  // namespace Claude
