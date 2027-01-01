#include "util/claude/claude_client.h"

#include <algorithm>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "util/aws/aws_signature.h"
#include "util/claude/claude_stand_in.h"
#include "util/claude/raw_json.h"
#include "util/clock.h"
#include "util/logging.h"

namespace Claude {

namespace {

using std::chrono::duration_cast;
using std::chrono::milliseconds;

constexpr const char* kApiVersion = "2026-10-21";
constexpr milliseconds kConnectTimeout{3000};
constexpr milliseconds kTotalTimeout{20000};
// With less than this the model can't answer, so an attempt would only cost money.
constexpr milliseconds kShortestAttempt{1000};
// The person is waiting: a service that asks for longer gets no retry.
constexpr milliseconds kLongestRetryWait{5000};
constexpr size_t kMaxResponseBytes = 8 * 1024 * 1024;
constexpr size_t kMaxErrorLength = 500;

double RandomFraction() {
    thread_local std::mt19937 generator{std::random_device{}()};
    return std::uniform_real_distribution<double>(0.0, 1.0)(generator);
}

char LowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// Header names come in whatever case the server used.
std::string Header(const Http::HttpResponse& response, std::string_view lowerName) {
    for (const auto& [name, value] : response.headers) {
        if (std::equal(name.begin(), name.end(), lowerName.begin(), lowerName.end(),
                [](char a, char b) { return LowerAscii(a) == b; })) {
            return value;
        }
    }
    return "";
}

// Nothing the service sends can add a line to the log, or much to one.
std::string ForLog(std::string_view text) {
    std::string safe;
    for (char c : text.substr(0, 100)) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
        safe += plain ? c : '?';
    }
    return safe;
}

std::string WithoutSecrets(std::string text, const std::vector<std::string>& secrets) {
    for (const std::string& secret : secrets) {
        if (secret.empty()) continue;
        for (size_t at = 0; (at = text.find(secret, at)) != std::string::npos;) {
            text.replace(at, secret.size(), "[removed]");
        }
    }
    return text;
}

Failure FailureFrom(int status) {
    switch (status) {
    case 401:
    case 403: return Failure::NotAuthorized;
    case 429: return Failure::RateLimited;
    case 503:
    case 529: return Failure::Overloaded;
    default: break;
    }
    return status >= 400 && status < 500 ? Failure::InvalidRequest : Failure::ServerError;
}

struct ServiceError {
    std::string type;
    std::string message;
};

// {"error":{"type":...,"message":...}} from Anthropic; {"message":...} or
// {"Message":...} from AWS itself.
ServiceError ReadError(const Http::HttpResponse& response) {
    const auto text = [](std::string_view object, std::string_view key) -> std::string {
        const auto raw = RawMember(object, key);
        return raw ? StringFromJson(*raw).value_or("") : "";
    };
    ServiceError result;
    if (IsJson(response.body)) {
        if (const auto error = RawMember(response.body, "error")) {
            result.type = text(*error, "type");
            result.message = text(*error, "message");
        }
        if (result.message.empty()) result.message = text(response.body, "message");
        if (result.message.empty()) result.message = text(response.body, "Message");
    }
    if (result.type.empty()) result.type = Header(response, "x-amzn-errortype");
    return result;
}

// The wait the service asks for, when it asks in whole seconds.
std::optional<milliseconds> RetryAfter(const Http::HttpResponse& response) {
    const std::string text = Header(response, "retry-after");
    if (text.empty() || text.size() > 6
        || text.find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    return std::chrono::seconds(std::stol(text));
}

}  // namespace

const char* FailureText(Failure failure) {
    switch (failure) {
    case Failure::None: return "none";
    case Failure::InvalidRequest: return "invalid_request";
    case Failure::NoCredentials: return "no_credentials";
    case Failure::NotAuthorized: return "not_authorized";
    case Failure::RateLimited: return "rate_limited";
    case Failure::Overloaded: return "overloaded";
    case Failure::ServerError: return "server_error";
    case Failure::ConnectionFailed: return "connection_failed";
    case Failure::BadResponse: return "bad_response";
    case Failure::DeadlinePassed: return "deadline_passed";
    }
    return "none";
}

struct HttpClaudeClient::Attempt {
    SendResult result;
    std::string errorType;
    bool mayRetry = false;
    std::optional<milliseconds> retryAfter;
};

HttpClaudeClient::HttpClaudeClient(ClaudeConfig config, Http::HttpClientPtr http,
    std::shared_ptr<Aws::CredentialChain> credentials)
    : HttpClaudeClient(std::move(config), std::move(http), std::move(credentials), Hooks{}) {}

HttpClaudeClient::HttpClaudeClient(ClaudeConfig config, Http::HttpClientPtr http,
    std::shared_ptr<Aws::CredentialChain> credentials, Hooks hooks)
    : config_(std::move(config)),
      http_(std::move(http)),
      credentials_(std::move(credentials)),
      hooks_(std::move(hooks)) {
    if (!hooks_.steadyNow) hooks_.steadyNow = [] { return std::chrono::steady_clock::now(); };
    if (!hooks_.sleep) hooks_.sleep = [](milliseconds wait) { std::this_thread::sleep_for(wait); };
    if (!hooks_.systemNowUs) hooks_.systemNowUs = Util::SystemClockUs;
    if (!hooks_.random) hooks_.random = RandomFraction;
}

std::string HttpClaudeClient::Url() const {
    switch (config_.source) {
    case Source::Bedrock:
        return config_.bedrockService == BedrockService::Mantle
            ? "https://bedrock-mantle." + config_.region + ".api.aws/anthropic/v1/messages"
            : "https://bedrock-runtime." + config_.region + ".amazonaws.com/anthropic/v1/messages";
    case Source::ClaudePlatformAws:
        return "https://aws-external-anthropic." + config_.region + ".api.aws/v1/messages";
    default: return "https://api.anthropic.com/v1/messages";
    }
}

std::string HttpClaudeClient::SigningService() const {
    if (config_.source == Source::ClaudePlatformAws) return "aws-external-anthropic";
    if (config_.source != Source::Bedrock || !config_.bedrockApiKey.empty()) return "";
    return config_.bedrockService == BedrockService::Mantle ? "bedrock-mantle" : "bedrock";
}

ProfilePlace HttpClaudeClient::WhereTheProfileGoes() const {
    // Bedrock ignores the header without an error, and the others the body.
    return config_.source == Source::Bedrock ? ProfilePlace::Body : ProfilePlace::Header;
}

CachePlace HttpClaudeClient::WhereTheCacheMarkGoes() const {
    return config_.source == Source::Bedrock && config_.bedrockService == BedrockService::Runtime
        ? CachePlace::LastBlock
        : CachePlace::TopLevel;
}

bool HttpClaudeClient::OffersToolSearch() const {
    return config_.source != Source::Bedrock || config_.bedrockService == BedrockService::Mantle;
}

SendResult HttpClaudeClient::Send(const MessagesRequest& request) {
    try {
        return SendWithRetry(request);
    } catch (const std::exception& error) {
        SendResult result;
        result.failure = Failure::InvalidRequest;
        result.error = error.what();
        LogError() << "[claude] event=not_sent failure=invalid_request\n";
        return result;
    }
}

SendResult HttpClaudeClient::SendWithRetry(const MessagesRequest& request) {
    const std::string body = BuildRequestBody(
        request, config_.model, WhereTheProfileGoes(), WhereTheCacheMarkGoes());
    const auto timeLeft = [&]() -> milliseconds {
        if (!request.deadline) return kTotalTimeout;
        return duration_cast<milliseconds>(*request.deadline - hooks_.steadyNow());
    };
    if (timeLeft() < kShortestAttempt) {
        SendResult result;
        result.failure = Failure::DeadlinePassed;
        result.error = "the deadline came before the request could be sent";
        LogWarning() << "[claude] event=not_sent failure=deadline_passed\n";
        return result;
    }

    for (int number = 1;; ++number) {
        const SteadyTime start = hooks_.steadyNow();
        Attempt attempt = SendOnce(request, body, std::min(timeLeft(), kTotalTimeout));
        SendResult& result = attempt.result;
        result.attempts = number;

        std::ostringstream line;
        line << "[claude] event=call source=" << SourceText(config_.source)
             << " attempt=" << number << " status=" << result.statusCode << " ms="
             << duration_cast<milliseconds>(hooks_.steadyNow() - start).count()
             << " request_id=" << ForLog(result.requestId);
        if (result.Ok()) {
            const Usage& usage = result.response->usage;
            line << " stop=" << ForLog(result.response->stopReasonText)
                 << " in=" << usage.inputTokens << " out=" << usage.outputTokens
                 << " cache_read=" << usage.cacheReadTokens
                 << " cache_write_5m=" << usage.cacheWrite5mTokens
                 << " cache_write_1h=" << usage.cacheWrite1hTokens << "\n";
            LogInfo() << line.str();
            return result;
        }
        line << " failure=" << FailureText(result.failure)
             << " type=" << ForLog(attempt.errorType) << "\n";
        LogWarning() << line.str();

        if (number > 1 || !attempt.mayRetry) return result;
        const milliseconds jittered(250 + static_cast<int>(500 * hooks_.random()));
        const milliseconds wait = std::max(jittered, attempt.retryAfter.value_or(jittered));
        if (wait > kLongestRetryWait || timeLeft() < wait + kShortestAttempt) return result;
        hooks_.sleep(wait);
        // A sleep can run late. The first answer says more than "deadline passed".
        if (timeLeft() < kShortestAttempt) return result;
    }
}

HttpClaudeClient::Attempt HttpClaudeClient::SendOnce(
    const MessagesRequest& request, const std::string& body, milliseconds timeout) {
    Attempt attempt;
    SendResult& result = attempt.result;

    Http::HttpRequest http;
    http.method = "POST";
    http.url = Url();
    http.body = body;
    http.headers["content-type"] = "application/json";
    http.headers["anthropic-version"] = kApiVersion;
    if (request.toolChanges) http.headers["anthropic-beta"] = kToolChangesBeta;
    if (WhereTheProfileGoes() == ProfilePlace::Header && !request.userProfileId.empty()) {
        http.headers[kUserProfileHeader] = request.userProfileId;
    }
    http.maxResponseBytes = kMaxResponseBytes;
    http.webOnly = true;

    std::vector<std::string> secrets = {config_.anthropicApiKey, config_.bedrockApiKey};
    if (config_.source == Source::ClaudePlatformAws) {
        http.headers["anthropic-workspace-id"] = config_.workspaceId;
    }
    const std::string signingService = SigningService();
    if (!signingService.empty()) {
        // Finding credentials can take a few seconds the first time.
        const SteadyTime start = hooks_.steadyNow();
        const Aws::CredentialsResult found = credentials_->Get();
        timeout -= duration_cast<milliseconds>(hooks_.steadyNow() - start);
        if (!found.credentials) {
            result.failure = Failure::NoCredentials;
            result.error = found.error;
            return attempt;
        }
        if (timeout < kShortestAttempt) {
            result.failure = Failure::DeadlinePassed;
            result.error = "finding AWS credentials took all the time there was";
            return attempt;
        }
        Aws::SigningInput input;
        input.method = http.method;
        input.url = http.url;
        input.headers = {http.headers.begin(), http.headers.end()};
        input.body = http.body;
        input.region = config_.region;
        input.service = signingService;
        input.timeUs = hooks_.systemNowUs();
        for (const auto& [name, value] : Aws::SignRequest(input, *found.credentials).headers) {
            http.headers[name] = value;
        }
        secrets.push_back(found.credentials->secretAccessKey);
        secrets.push_back(found.credentials->sessionToken);
        secrets.push_back(found.credentials->accessKeyId);
    } else if (config_.source == Source::Bedrock) {
        http.headers["Authorization"] = "Bearer " + config_.bedrockApiKey;
    } else {
        http.headers["x-api-key"] = config_.anthropicApiKey;
    }
    http.timeoutMilliseconds = static_cast<long>(timeout.count());
    http.connectTimeoutMilliseconds =
        static_cast<long>(std::min(kConnectTimeout, timeout).count());

    Http::HttpResponse answer;
    try {
        answer = http_->Execute(http);
    } catch (const std::exception& error) {
        result.failure = Failure::ConnectionFailed;
        result.error = WithoutSecrets(error.what(), secrets);
        return attempt;
    }

    result.statusCode = answer.statusCode;
    result.requestId = Header(answer, "request-id");
    if (result.requestId.empty()) result.requestId = Header(answer, "x-amzn-requestid");
    if (answer.statusCode == 200) {
        result.response = ParseResponse(answer.body);
        if (!result.response) {
            result.failure = Failure::BadResponse;
            result.error = "the answer isn't a Messages API response";
        }
        return attempt;
    }

    result.failure = FailureFrom(answer.statusCode);
    const ServiceError error = ReadError(answer);
    attempt.errorType = error.type;
    // AWS answers a bad signature with the whole canonical request, session token
    // included.
    result.error = WithoutSecrets(error.message, secrets).substr(0, kMaxErrorLength);
    attempt.mayRetry =
        (result.failure == Failure::RateLimited || result.failure == Failure::Overloaded)
        && Header(answer, "x-should-retry") != "false";
    attempt.retryAfter = RetryAfter(answer);
    return attempt;
}

ClaudeClientPtr MakeClaudeClient(const ClaudeConfig& config, Http::HttpClientPtr http) {
    std::ostringstream line;
    line << "[claude] event=configured source=" << SourceText(config.source)
         << " model=" << ForLog(config.model) << " region=" << ForLog(config.region) << "\n";
    LogInfo() << line.str();
    switch (config.source) {
    case Source::Off: return nullptr;
    case Source::StandIn: return MakeStandInFromSetting(config.standIn);
    default: break;
    }
    return std::make_shared<HttpClaudeClient>(
        config, http, std::make_shared<Aws::CredentialChain>(http));
}

}  // namespace Claude
