#include "util/claude/claude_config.h"

#include <stdexcept>
#include <utility>

namespace Claude {

namespace {

constexpr const char* kClaudeModel = "claude-haiku-5-5";
constexpr const char* kBedrockModel = "anthropic.claude-haiku-5-5";
// Bedrock's runtime address processes a model ID that starts with this in the US.
constexpr const char* kUsPrefix = "us.";

[[noreturn]] void Refuse(const std::string& name, const std::string& rule) {
    throw std::runtime_error(name + " " + rule);
}

template <class T, size_t N>
T ReadChoice(const Util::EnvironmentReader& environment, const std::string& name,
    const std::pair<const char*, T> (&choices)[N], T fallback) {
    const std::optional<std::string> value = environment(name);
    if (!value) return fallback;
    std::string known;
    for (const auto& [text, choice] : choices) {
        if (*value == text) return choice;
        if (!known.empty()) known += ", ";
        known += text;
    }
    Refuse(name, "must be one of " + known + ", not '" + *value + "'");
}

int ReadCount(const Util::EnvironmentReader& environment, const std::string& name,
    int highest, int fallback) {
    const std::optional<std::string> value = environment(name);
    if (!value) return fallback;
    int count = 0;
    for (char c : *value) {
        if (c < '0' || c > '9' || value->size() > 4) {
            count = 0;
            break;
        }
        count = count * 10 + (c - '0');
    }
    if (count < 1 || count > highest) {
        Refuse(name, "must be a whole number from 1 to " + std::to_string(highest) + ", not '"
            + *value + "'");
    }
    return count;
}

bool AllOf(const std::string& text, bool (*good)(char)) {
    for (char c : text) {
        if (!good(c)) return false;
    }
    return true;
}

bool IsAlphanumeric(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// A value that goes into a request header, so it may hold no space or line
// break. The message leaves the value out: it may be a key pasted wrong.
std::string ReadHeaderValue(const Util::EnvironmentReader& environment, const std::string& name) {
    const std::string value = environment(name).value_or("");
    if (!AllOf(value, [](char c) { return c > ' ' && c < 0x7F; })) {
        Refuse(name, "has a space, a line break or another character no key has");
    }
    return value;
}

Source ReadSource(const Util::EnvironmentReader& environment) {
    static constexpr std::pair<const char*, Source> kSources[] = {
        {"off", Source::Off},
        {"bedrock", Source::Bedrock},
        {"claude_platform_aws", Source::ClaudePlatformAws},
        {"claude_api", Source::ClaudeApi},
        {"stand_in", Source::StandIn},
    };
    return ReadChoice(environment, kSourceEnvVar, kSources, Source::Off);
}

}  // namespace

const char* SourceText(Source source) {
    switch (source) {
    case Source::Off: return "off";
    case Source::Bedrock: return "bedrock";
    case Source::ClaudePlatformAws: return "claude_platform_aws";
    case Source::ClaudeApi: return "claude_api";
    case Source::StandIn: return "stand_in";
    }
    return "off";
}

ClaudeConfig ClaudeConfig::FromEnvironment(const Util::EnvironmentReader& environment) {
    static constexpr std::pair<const char*, BedrockService> kServices[] = {
        {"runtime", BedrockService::Runtime}, {"mantle", BedrockService::Mantle}};
    static constexpr std::pair<const char*, Endpoint> kEndpoints[] = {
        {"global", Endpoint::Global}, {"us", Endpoint::Us}};

    ClaudeConfig config;
    config.source = ReadSource(environment);
    config.region = environment("HONUWARE_ASSISTANT_REGION").value_or(config.region);
    // It becomes part of the address requests go to.
    if (!AllOf(config.region, [](char c) { return IsAlphanumeric(c) || c == '-'; })) {
        Refuse("HONUWARE_ASSISTANT_REGION",
            "must be an AWS region such as us-west-2, not '" + config.region + "'");
    }
    config.bedrockService = ReadChoice(
        environment, "HONUWARE_ASSISTANT_BEDROCK_SERVICE", kServices, config.bedrockService);
    config.endpoint =
        ReadChoice(environment, "HONUWARE_ASSISTANT_ENDPOINT", kEndpoints, config.endpoint);
    config.bedrockApiKey = ReadHeaderValue(environment, "HONUWARE_ASSISTANT_BEDROCK_API_KEY");
    config.anthropicApiKey = ReadHeaderValue(environment, "HONUWARE_ASSISTANT_ANTHROPIC_API_KEY");
    config.workspaceId = ReadHeaderValue(environment, "HONUWARE_ASSISTANT_WORKSPACE_ID");
    config.workers = ReadCount(environment, "HONUWARE_ASSISTANT_WORKERS", 64, config.workers);
    config.queueSize = ReadCount(environment, "HONUWARE_ASSISTANT_QUEUE", 1000, config.queueSize);
    config.standIn = environment("HONUWARE_ASSISTANT_STAND_IN").value_or(config.standIn);

    const bool bedrock = config.source == Source::Bedrock;
    const bool usOnly = config.endpoint == Endpoint::Us;
    const std::optional<std::string> model = environment("HONUWARE_ASSISTANT_MODEL");
    // "us" promises that requests stay in the US. Where this code can't ask for
    // that, starting anyway would break the promise without a word.
    if (usOnly && (config.source == Source::ClaudeApi || config.source == Source::ClaudePlatformAws)) {
        Refuse("HONUWARE_ASSISTANT_ENDPOINT", "=us works only with HONUWARE_ASSISTANT_SOURCE=bedrock");
    }
    if (bedrock && usOnly && config.bedrockService == BedrockService::Mantle && !model) {
        Refuse("HONUWARE_ASSISTANT_ENDPOINT",
            "=us with HONUWARE_ASSISTANT_BEDROCK_SERVICE=mantle needs HONUWARE_ASSISTANT_MODEL "
            "set to a model ID that stays in the US");
    }
    if (bedrock && usOnly && config.bedrockService == BedrockService::Runtime && model
        && !model->starts_with(kUsPrefix)) {
        Refuse("HONUWARE_ASSISTANT_ENDPOINT",
            "=us needs a HONUWARE_ASSISTANT_MODEL that starts with '" + std::string(kUsPrefix)
                + "', which stays in the US, not '" + *model + "'");
    }
    if (model) {
        config.model = *model;
    } else if (!bedrock) {
        config.model = kClaudeModel;
    } else if (config.bedrockService == BedrockService::Mantle) {
        config.model = kBedrockModel;
    } else {
        config.model = std::string(usOnly ? kUsPrefix : "global.") + kBedrockModel;
    }

    if (const auto prices = environment("HONUWARE_ASSISTANT_PRICES")) {
        config.prices = ParsePrices(*prices);
    } else if (bedrock && usOnly) {
        config.prices = kHaiku55UsPrices;
    }

    if (config.source == Source::ClaudeApi && config.anthropicApiKey.empty()) {
        Refuse("HONUWARE_ASSISTANT_ANTHROPIC_API_KEY",
            "must be set when HONUWARE_ASSISTANT_SOURCE is claude_api");
    }
    if (config.source == Source::ClaudePlatformAws && config.workspaceId.empty()) {
        Refuse("HONUWARE_ASSISTANT_WORKSPACE_ID",
            "must be set when HONUWARE_ASSISTANT_SOURCE is claude_platform_aws");
    }
    return config;
}

void RefuseStandInInProduction(bool productionMode, const Util::EnvironmentReader& environment) {
    if (productionMode && ReadSource(environment) == Source::StandIn) {
        Refuse(kSourceEnvVar,
            "is stand_in but this server is in production mode. The stand-in model makes its "
            "answers up; choose a real source, or off, and restart.");
    }
}

}  // namespace Claude
