#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "util/aws/aws_credentials.h"
#include "util/claude/claude_config.h"
#include "util/claude/claude_messages.h"
#include "util/http/http_client.h"

namespace Claude {

// Why a request got no response.
enum class Failure {
    None,
    InvalidRequest,    // refused as wrong: 400 and the like, or never sent
    NoCredentials,     // no AWS credentials on this machine; never sent
    NotAuthorized,     // 401 or 403: the key, the policy or the model's access
    RateLimited,       // 429
    Overloaded,        // 503 or 529
    ServerError,       // any other status
    ConnectionFailed,  // no answer, or not in time
    BadResponse,       // an answer this code can't read
    DeadlinePassed,    // the request's deadline came before it could be sent
};

const char* FailureText(Failure failure);

struct SendResult {
    // Set when the model answered, a refusal and a max_tokens stop included.
    std::optional<Response> response;
    Failure failure = Failure::None;
    int statusCode = 0;  // the last answer's; 0 when there was none
    // What went wrong, for a developer: the service's own words, with this
    // server's keys taken out. It may quote the request, so don't log it, and
    // don't show it to a member.
    std::string error;
    std::string requestId;  // what Anthropic or AWS support asks for
    int attempts = 0;

    bool Ok() const { return response.has_value(); }
};

// One Claude model behind one address. A server makes one at start-up and shares
// it between threads:
//
//   auto config = Claude::ClaudeConfig::FromEnvironment();
//   if (auto client = Claude::MakeClaudeClient(config)) {
//       webApp.SetService<Claude::ClaudeClient>(client);
//   }
class ClaudeClient {
public:
    virtual ~ClaudeClient() = default;

    // Sends one request and waits for the answer: up to 20 seconds, twice when
    // it retries, and never past the request's deadline. So call it from a
    // thread that may wait, with no database transaction open. Never throws.
    virtual SendResult Send(const MessagesRequest& request) = 0;

    // Whether a request may defer tools and send the tool search tool
    // (kToolSearchToolType). Where it may not, send every tool loaded.
    virtual bool OffersToolSearch() const { return true; }

    // Whether a conversation may load a deferred tool later on (kToolChangesBeta).
    // The sources that have the one have the other.
    virtual bool OffersToolChanges() const { return OffersToolSearch(); }

protected:
    ClaudeClient() = default;
    ClaudeClient(const ClaudeClient&) = delete;
    ClaudeClient& operator=(const ClaudeClient&) = delete;
};

using ClaudeClientPtr = std::shared_ptr<ClaudeClient>;

// The client `config` asks for; nullptr when its source is Off. Throws
// std::runtime_error when the stand-in's file can't be read or is wrong.
ClaudeClientPtr MakeClaudeClient(
    const ClaudeConfig& config, Http::HttpClientPtr http = Http::MakeHttpClient());

// The client for the three real sources. One retry, after about half a second or
// the wait the service asks for, on 429, 503 and 529.
class HttpClaudeClient : public ClaudeClient {
public:
    using SteadyTime = std::chrono::steady_clock::time_point;

    // What a test replaces. One left empty gets the real thing.
    struct Hooks {
        std::function<SteadyTime()> steadyNow;
        std::function<void(std::chrono::milliseconds)> sleep;
        // The real clock, for signatures (Util::SystemClockUs).
        std::function<int64_t()> systemNowUs;
        // From 0 up to 1: spreads out the retries of many servers.
        std::function<double()> random;
    };

    // `credentials` signs for Bedrock (without a Bedrock key) and for Claude
    // Platform on AWS; the other ways don't use it.
    HttpClaudeClient(ClaudeConfig config, Http::HttpClientPtr http,
        std::shared_ptr<Aws::CredentialChain> credentials);
    HttpClaudeClient(ClaudeConfig config, Http::HttpClientPtr http,
        std::shared_ptr<Aws::CredentialChain> credentials, Hooks hooks);

    SendResult Send(const MessagesRequest& request) override;

    // The Claude API, Claude Platform on AWS and Bedrock's bedrock-mantle are
    // documented to have tool search. On bedrock-runtime the documentation has it
    // for the InvokeModel API only, which isn't the address this client posts to
    // there, so it's taken as not offered. Tool changes are documented for the same
    // sources, and not for the InvokeModel API either.
    // https://platform.claude.com/docs/en/agents-and-tools/tool-use/tool-search-tool#availability
    bool OffersToolSearch() const override;

private:
    struct Attempt;

    SendResult SendWithRetry(const MessagesRequest& request);
    Attempt SendOnce(const MessagesRequest& request, const std::string& body,
        std::chrono::milliseconds timeout);
    ProfilePlace WhereTheProfileGoes() const;
    CachePlace WhereTheCacheMarkGoes() const;
    std::string Url() const;
    // The AWS service name to sign for; empty when a key goes in a header.
    std::string SigningService() const;

    const ClaudeConfig config_;
    const Http::HttpClientPtr http_;
    const std::shared_ptr<Aws::CredentialChain> credentials_;
    Hooks hooks_;
};

}  // namespace Claude
