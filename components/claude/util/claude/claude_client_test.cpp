#include "util/claude/claude_client.h"

#include <iostream>
#include <map>
#include <sstream>
#include <vector>

#include <gtest/gtest.h>

#include "util/claude/claude_stand_in.h"
#include "util/claude/raw_json.h"
#include "util/http/http_client_test_util.h"

namespace Claude {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr const char* kAnswer =
    R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5",)"
    R"("content":[{"type":"text","text":"Hello"}],"stop_reason":"end_turn",)"
    R"("usage":{"input_tokens":12,"output_tokens":3}})";

// Everything written to the log while it lives.
class LogCapture {
public:
    LogCapture() : original_(std::cout.rdbuf(buffer_.rdbuf())) {}
    ~LogCapture() { std::cout.rdbuf(original_); }
    std::string Text() const { return buffer_.str(); }

private:
    std::ostringstream buffer_;
    std::streambuf* original_;
};

// A client whose clock, sleep, chance, AWS credentials and network are all here.
struct Bench {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    HttpClaudeClient::SteadyTime now{seconds(1000)};
    std::vector<milliseconds> sleeps;
    double random = 0.0;
    milliseconds callTakes{0};
    milliseconds credentialLookupTakes{0};
    std::map<std::string, std::string> environment = {
        {"AWS_ACCESS_KEY_ID", "AKIDEXAMPLE"},
        {"AWS_SECRET_ACCESS_KEY", "aws-secret-value"},
        {"AWS_SESSION_TOKEN", "aws-session-value"}};
    ClaudeConfig config;

    explicit Bench(Source source) {
        config.source = source;
        config.model = "the-model";
        config.anthropicApiKey = source == Source::ClaudeApi ? "sk-ant-value" : "";
        config.workspaceId = source == Source::ClaudePlatformAws ? "wrkspc_1" : "";
    }

    SendResult Send(const MessagesRequest& request) {
        Aws::CredentialChain::Hooks awsHooks;
        awsHooks.environment = [this](const std::string& name) -> std::optional<std::string> {
            // The first thing a lookup reads, once.
            if (name == "AWS_ACCESS_KEY_ID") now += credentialLookupTakes;
            const auto found = environment.find(name);
            return found == environment.end() ? std::nullopt : std::optional(found->second);
        };
        awsHooks.readFile = [](const std::string&) { return std::nullopt; };
        awsHooks.nowUs = [] { return int64_t{1440938160000000}; };
        HttpClaudeClient::Hooks hooks;
        hooks.steadyNow = [this] { return now; };
        hooks.sleep = [this](milliseconds wait) {
            sleeps.push_back(wait);
            now += wait;
        };
        hooks.systemNowUs = [] { return int64_t{1440938160000000}; };  // 20150830T123600Z
        hooks.random = [this] { return random; };
        HttpClaudeClient client(
            config, http, std::make_shared<Aws::CredentialChain>(http, awsHooks), hooks);
        return client.Send(request);
    }

    const Http::HttpRequest& LastRequest() const { return http->GetRequests().back(); }
};

MessagesRequest Question(const std::string& contentJson = R"("Hi")") {
    MessagesRequest request;
    request.messages.push_back({Role::User, contentJson});
    return request;
}

std::string HeaderOf(const Http::HttpRequest& request, const std::string& name) {
    const auto found = request.headers.find(name);
    return found == request.headers.end() ? "(none)" : found->second;
}

void QueueStatus(Bench& bench, int status, std::map<std::string, std::string> headers = {}) {
    Http::HttpResponse response;
    response.statusCode = status;
    response.headers = std::move(headers);
    response.body = R"({"type":"error","error":{"type":"some_error","message":"Not now"}})";
    bench.http->QueueResponse(response);
}

// Bedrock, signed.

TEST(ClaudeClientTest, BedrockRuntimeIsSignedAsBedrock) {
    Bench bench(Source::Bedrock);
    bench.http->QueueResponse(200, kAnswer);

    ASSERT_TRUE(bench.Send(Question()).Ok());

    const Http::HttpRequest& sent = bench.LastRequest();
    EXPECT_EQ(sent.method, "POST");
    EXPECT_EQ(sent.url, "https://bedrock-runtime.us-west-2.amazonaws.com/anthropic/v1/messages");
    EXPECT_EQ(HeaderOf(sent, "anthropic-version"), "2026-10-21");
    EXPECT_EQ(HeaderOf(sent, "content-type"), "application/json");
    EXPECT_EQ(HeaderOf(sent, "x-amz-security-token"), "aws-session-value");
    const std::string authorization = HeaderOf(sent, "Authorization");
    EXPECT_NE(authorization.find(
                  "Credential=AKIDEXAMPLE/20150830/us-west-2/bedrock/aws4_request"),
        std::string::npos)
        << authorization;
    EXPECT_NE(authorization.find("anthropic-version"), std::string::npos) << authorization;
    EXPECT_EQ(HeaderOf(sent, "x-api-key"), "(none)");
    EXPECT_TRUE(sent.webOnly);
}

TEST(ClaudeClientTest, BedrockMantleIsSignedAsBedrockMantle) {
    Bench bench(Source::Bedrock);
    bench.config.bedrockService = BedrockService::Mantle;
    bench.config.region = "us-east-1";
    bench.http->QueueResponse(200, kAnswer);

    ASSERT_TRUE(bench.Send(Question()).Ok());

    const Http::HttpRequest& sent = bench.LastRequest();
    EXPECT_EQ(sent.url, "https://bedrock-mantle.us-east-1.api.aws/anthropic/v1/messages");
    EXPECT_EQ(HeaderOf(sent, "anthropic-version"), "2026-10-21");
    EXPECT_NE(HeaderOf(sent, "Authorization").find("/us-east-1/bedrock-mantle/aws4_request"),
        std::string::npos);
}

TEST(ClaudeClientTest, BedrockKeyGoesInsteadOfASignature) {
    Bench bench(Source::Bedrock);
    bench.config.bedrockApiKey = "bedrock-key-value";
    bench.environment.clear();  // and needs no AWS credentials
    bench.http->QueueResponse(200, kAnswer);

    ASSERT_TRUE(bench.Send(Question()).Ok());

    const Http::HttpRequest& sent = bench.LastRequest();
    EXPECT_EQ(sent.url, "https://bedrock-runtime.us-west-2.amazonaws.com/anthropic/v1/messages");
    EXPECT_EQ(HeaderOf(sent, "Authorization"), "Bearer bedrock-key-value");
    EXPECT_EQ(HeaderOf(sent, "x-amz-date"), "(none)");
}

TEST(ClaudeClientTest, ClaudePlatformOnAwsIsSignedAndNamesItsWorkspace) {
    Bench bench(Source::ClaudePlatformAws);
    bench.http->QueueResponse(200, kAnswer);

    ASSERT_TRUE(bench.Send(Question()).Ok());

    const Http::HttpRequest& sent = bench.LastRequest();
    EXPECT_EQ(sent.url, "https://aws-external-anthropic.us-west-2.api.aws/v1/messages");
    EXPECT_EQ(HeaderOf(sent, "anthropic-version"), "2026-10-21");
    EXPECT_EQ(HeaderOf(sent, "anthropic-workspace-id"), "wrkspc_1");
    const std::string authorization = HeaderOf(sent, "Authorization");
    EXPECT_NE(authorization.find("/us-west-2/aws-external-anthropic/aws4_request"),
        std::string::npos)
        << authorization;
    EXPECT_NE(authorization.find("anthropic-workspace-id"), std::string::npos) << authorization;
}

TEST(ClaudeClientTest, ClaudeApiSendsItsKey) {
    Bench bench(Source::ClaudeApi);
    bench.http->QueueResponse(200, kAnswer);

    ASSERT_TRUE(bench.Send(Question()).Ok());

    const Http::HttpRequest& sent = bench.LastRequest();
    EXPECT_EQ(sent.url, "https://api.anthropic.com/v1/messages");
    EXPECT_EQ(HeaderOf(sent, "anthropic-version"), "2026-10-21");
    EXPECT_EQ(HeaderOf(sent, "x-api-key"), "sk-ant-value");
    EXPECT_EQ(HeaderOf(sent, "Authorization"), "(none)");
}

// Every way of reaching Claude, with the profile where that service reads it:
// one sent in the wrong place is ignored without an error.
TEST(ClaudeClientTest, TheProfileAndThePersonGoOutOnEveryTransport) {
    struct Transport {
        const char* name;
        Source source;
        BedrockService service;
        const char* bedrockKey;
        bool inBody;
    };
    for (const Transport& transport : {
             Transport{"runtime", Source::Bedrock, BedrockService::Runtime, "", true},
             Transport{"runtime with a key", Source::Bedrock, BedrockService::Runtime, "key", true},
             Transport{"mantle", Source::Bedrock, BedrockService::Mantle, "", true},
             Transport{"claude_platform_aws", Source::ClaudePlatformAws, BedrockService::Runtime, "", false},
             Transport{"claude_api", Source::ClaudeApi, BedrockService::Runtime, "", false}}) {
        SCOPED_TRACE(transport.name);
        Bench bench(transport.source);
        bench.config.bedrockService = transport.service;
        bench.config.bedrockApiKey = transport.bedrockKey;
        bench.http->QueueResponse(200, kAnswer);
        bench.http->QueueResponse(200, kAnswer);
        MessagesRequest request = Question();
        request.userProfileId = "uprof_1";
        request.userId = "abc123";

        ASSERT_TRUE(bench.Send(request).Ok());
        const Http::HttpRequest tagged = bench.LastRequest();
        EXPECT_EQ(RawMember(tagged.body, "metadata"), R"({"user_id":"abc123"})") << tagged.body;
        EXPECT_EQ(RawMember(tagged.body, "user_profile_id").value_or("(none)"),
            transport.inBody ? R"("uprof_1")" : "(none)");
        EXPECT_EQ(HeaderOf(tagged, "anthropic-user-profile-id"),
            transport.inBody ? "(none)" : "uprof_1");
        if (transport.source == Source::ClaudePlatformAws) {
            EXPECT_NE(HeaderOf(tagged, "Authorization").find("anthropic-user-profile-id"),
                std::string::npos) << "signed with the rest";
        }

        // Without them the request is the one that always went out.
        ASSERT_TRUE(bench.Send(Question()).Ok());
        const Http::HttpRequest plain = bench.LastRequest();
        EXPECT_EQ(plain.body, BuildRequestBody(Question(), "the-model"));
        EXPECT_EQ(RawMember(plain.body, "metadata"), std::nullopt);
        EXPECT_EQ(RawMember(plain.body, "user_profile_id"), std::nullopt);
        EXPECT_EQ(HeaderOf(plain, "anthropic-user-profile-id"), "(none)");
    }
}

// bedrock-runtime answers 400 to a top-level cache_control.
TEST(ClaudeClientTest, TheConversationIsCachedTheWayEachTransportTakes) {
    struct Transport {
        const char* name;
        Source source;
        BedrockService service;
        const char* bedrockKey;
        bool topLevel;
    };
    const std::string mark = R"("cache_control":{"type":"ephemeral","ttl":"5m"})";
    for (const Transport& transport : {
             Transport{"runtime", Source::Bedrock, BedrockService::Runtime, "", false},
             Transport{"runtime with a key", Source::Bedrock, BedrockService::Runtime, "key", false},
             Transport{"mantle", Source::Bedrock, BedrockService::Mantle, "", true},
             Transport{"claude_platform_aws", Source::ClaudePlatformAws, BedrockService::Runtime, "", true},
             Transport{"claude_api", Source::ClaudeApi, BedrockService::Runtime, "", true}}) {
        SCOPED_TRACE(transport.name);
        Bench bench(transport.source);
        bench.config.bedrockService = transport.service;
        bench.config.bedrockApiKey = transport.bedrockKey;
        bench.http->QueueResponse(200, kAnswer);
        MessagesRequest request = Question(R"([{"type":"text","text":"Hi"}])");
        request.cacheConversation = true;

        ASSERT_TRUE(bench.Send(request).Ok());

        const std::string body = bench.LastRequest().body;
        EXPECT_EQ(RawMember(body, "cache_control").has_value(), transport.topLevel) << body;
        EXPECT_EQ(RawMember(body, "messages"),
            R"([{"role":"user","content":[{"type":"text","text":"Hi")"
                + (transport.topLevel ? "" : "," + mark) + "}]}]") << body;
    }
}

TEST(ClaudeClientTest, SendsTheBodyWithTheStoredMessageByteForByte) {
    const std::string stored =
        R"([ {"type":"thinking", "thinking":"","signature":"a\/b\u002B=="},{"n":1.50, "a":1e2} ])";
    Bench bench(Source::ClaudeApi);
    bench.http->QueueResponse(200, kAnswer);
    MessagesRequest request = Question();
    request.messages.push_back({Role::Assistant, stored});
    request.messages.push_back({Role::User, R"("Go on")"});

    ASSERT_TRUE(bench.Send(request).Ok());

    EXPECT_EQ(bench.LastRequest().body, BuildRequestBody(request, "the-model"));
    EXPECT_NE(bench.LastRequest().body.find(R"({"role":"assistant","content":)" + stored + "}"),
        std::string::npos);
}

TEST(ClaudeClientTest, NoKeyOrMessageTextIsLogged) {
    for (Source source : {Source::Bedrock, Source::ClaudePlatformAws, Source::ClaudeApi}) {
        for (bool withBedrockKey : {false, true}) {
            Bench bench(source);
            if (withBedrockKey) bench.config.bedrockApiKey = "bedrock-key-value";
            // As AWS does with a bad signature, the service quotes the request.
            Http::HttpResponse refused;
            refused.statusCode = 403;
            refused.headers["x-amzn-RequestId"] = "req-1\nforged=line";
            refused.body = R"({"message":"Canonical: aws-session-value AKIDEXAMPLE )"
                           R"(sk-ant-value bedrock-key-value aws-secret-value"})";
            bench.http->QueueResponse(200, kAnswer);
            bench.http->QueueResponse(refused);
            LogCapture log;

            bench.Send(Question(R"("my private question")"));
            const SendResult failed = bench.Send(Question(R"("my private question")"));
            MakeClaudeClient(bench.config, bench.http);

            EXPECT_NE(log.Text().find("event=call source=" + std::string(SourceText(source))),
                std::string::npos);
            EXPECT_EQ(log.Text().find("\nforged"), std::string::npos);
            std::vector<std::string> secrets = {"private question", "Hello", "Canonical"};
            for (const char* key : {"aws-session-value", "aws-secret-value", "AKIDEXAMPLE",
                     "sk-ant-value", "bedrock-key-value"}) {
                secrets.push_back(key);
            }
            for (const std::string& secret : secrets) {
                EXPECT_EQ(log.Text().find(secret), std::string::npos) << secret;
            }
            EXPECT_EQ(failed.failure, Failure::NotAuthorized);
            EXPECT_NE(failed.error.find("[removed]"), std::string::npos) << failed.error;
            // Whatever key the request carried is out of the error too.
            for (const auto& [name, value] : bench.LastRequest().headers) {
                if (name == "x-api-key" || name == "x-amz-security-token") {
                    EXPECT_EQ(failed.error.find(value), std::string::npos) << name;
                }
            }
        }
    }
}

TEST(ClaudeClientTest, TheAnswerComesBackWithItsRequestId) {
    Bench bench(Source::ClaudeApi);
    Http::HttpResponse answer;
    answer.statusCode = 200;
    answer.body = kAnswer;
    answer.headers["Request-Id"] = "req_abc";
    bench.http->QueueResponse(answer);

    const SendResult result = bench.Send(Question());

    ASSERT_TRUE(result.Ok());
    EXPECT_EQ(result.failure, Failure::None);
    EXPECT_EQ(result.response->text, "Hello");
    EXPECT_EQ(result.response->usage.inputTokens, 12);
    EXPECT_EQ(result.requestId, "req_abc");
    EXPECT_EQ(result.attempts, 1);
}

// Failures.

TEST(ClaudeClientTest, EachStatusIsATypedFailure) {
    const std::vector<std::pair<int, Failure>> cases = {
        {400, Failure::InvalidRequest}, {401, Failure::NotAuthorized},
        {403, Failure::NotAuthorized}, {404, Failure::InvalidRequest},
        {413, Failure::InvalidRequest}, {429, Failure::RateLimited},
        {500, Failure::ServerError}, {502, Failure::ServerError},
        {503, Failure::Overloaded}, {529, Failure::Overloaded}, {301, Failure::ServerError}};
    for (const auto& [status, failure] : cases) {
        Bench bench(Source::ClaudeApi);
        QueueStatus(bench, status);
        QueueStatus(bench, status);

        const SendResult result = bench.Send(Question());

        EXPECT_FALSE(result.Ok()) << status;
        EXPECT_EQ(result.failure, failure) << status;
        EXPECT_EQ(result.statusCode, status);
        EXPECT_EQ(result.error, "Not now") << status;
    }
}

TEST(ClaudeClientTest, FailureTextNamesEachOne) {
    EXPECT_STREQ(FailureText(Failure::None), "none");
    EXPECT_STREQ(FailureText(Failure::InvalidRequest), "invalid_request");
    EXPECT_STREQ(FailureText(Failure::NoCredentials), "no_credentials");
    EXPECT_STREQ(FailureText(Failure::NotAuthorized), "not_authorized");
    EXPECT_STREQ(FailureText(Failure::RateLimited), "rate_limited");
    EXPECT_STREQ(FailureText(Failure::Overloaded), "overloaded");
    EXPECT_STREQ(FailureText(Failure::ServerError), "server_error");
    EXPECT_STREQ(FailureText(Failure::ConnectionFailed), "connection_failed");
    EXPECT_STREQ(FailureText(Failure::BadResponse), "bad_response");
    EXPECT_STREQ(FailureText(Failure::DeadlinePassed), "deadline_passed");
}

TEST(ClaudeClientTest, AConnectionErrorIsAFailureAndIsNotRetried) {
    Bench bench(Source::ClaudeApi);
    bench.http->QueueError("timed out");

    const SendResult result = bench.Send(Question());

    EXPECT_EQ(result.failure, Failure::ConnectionFailed);
    EXPECT_EQ(result.error, "timed out");
    EXPECT_EQ(result.attempts, 1);
    EXPECT_EQ(bench.http->GetRequestCount(), 1u);
}

TEST(ClaudeClientTest, AnAnswerThatIsNotAMessageIsABadResponse) {
    for (const char* body : {"<html>", "{}", ""}) {
        Bench bench(Source::ClaudeApi);
        bench.http->QueueResponse(200, body);
        EXPECT_EQ(bench.Send(Question()).failure, Failure::BadResponse) << body;
    }
}

TEST(ClaudeClientTest, WithoutAwsCredentialsNothingIsSentToTheModel) {
    Bench bench(Source::Bedrock);
    bench.environment = {{"AWS_EC2_METADATA_DISABLED", "true"}};

    const SendResult result = bench.Send(Question());

    EXPECT_EQ(result.failure, Failure::NoCredentials);
    EXPECT_NE(result.error.find("no AWS credentials found"), std::string::npos) << result.error;
    EXPECT_EQ(bench.http->GetRequestCount(), 0u);
}

TEST(ClaudeClientTest, ARequestItCannotBuildIsAFailureNotAnException) {
    Bench bench(Source::ClaudeApi);

    const SendResult result = bench.Send(Question("not json"));

    EXPECT_EQ(result.failure, Failure::InvalidRequest);
    EXPECT_EQ(result.attempts, 0);
    EXPECT_EQ(bench.http->GetRequestCount(), 0u);
}

// Timeouts, the retry and the deadline.

TEST(ClaudeClientTest, WaitsThreeSecondsToConnectAndTwentyInAll) {
    Bench bench(Source::ClaudeApi);
    bench.http->QueueResponse(200, kAnswer);

    bench.Send(Question());

    EXPECT_EQ(bench.LastRequest().connectTimeoutMilliseconds, 3000);
    EXPECT_EQ(bench.LastRequest().timeoutMilliseconds, 20000);
    EXPECT_GT(bench.LastRequest().maxResponseBytes, 0u);
}

TEST(ClaudeClientTest, RetriesOnceWhenTheServiceIsBusy) {
    for (int status : {429, 503, 529}) {
        Bench bench(Source::ClaudeApi);
        QueueStatus(bench, status);
        bench.http->QueueResponse(200, kAnswer);

        const SendResult result = bench.Send(Question());

        EXPECT_TRUE(result.Ok()) << status;
        EXPECT_EQ(result.attempts, 2) << status;
        EXPECT_EQ(bench.sleeps, std::vector{milliseconds(250)}) << status;
        ASSERT_EQ(bench.http->GetRequestCount(), 2u);
        EXPECT_EQ(bench.http->GetRequests()[0].body, bench.http->GetRequests()[1].body);
    }
}

TEST(ClaudeClientTest, NeverRetriesTwice) {
    Bench bench(Source::ClaudeApi);
    QueueStatus(bench, 529);
    QueueStatus(bench, 429);
    bench.http->QueueResponse(200, kAnswer);

    const SendResult result = bench.Send(Question());

    EXPECT_EQ(result.failure, Failure::RateLimited);
    EXPECT_EQ(result.attempts, 2);
    EXPECT_EQ(bench.http->GetRequestCount(), 2u);
}

TEST(ClaudeClientTest, DoesNotRetryWhatWouldFailAgain) {
    for (int status : {400, 401, 403, 404, 500, 502}) {
        Bench bench(Source::ClaudeApi);
        QueueStatus(bench, status);
        bench.http->QueueResponse(200, kAnswer);

        EXPECT_FALSE(bench.Send(Question()).Ok()) << status;
        EXPECT_EQ(bench.http->GetRequestCount(), 1u) << status;
    }
}

TEST(ClaudeClientTest, TheRetryWaitIsSpreadOut) {
    Bench bench(Source::ClaudeApi);
    bench.random = 0.999;
    QueueStatus(bench, 529);
    bench.http->QueueResponse(200, kAnswer);

    bench.Send(Question());

    EXPECT_EQ(bench.sleeps, std::vector{milliseconds(749)});
}

TEST(ClaudeClientTest, WaitsAsLongAsTheServiceAsksButNotTooLong) {
    Bench shortWait(Source::ClaudeApi);
    QueueStatus(shortWait, 429, {{"Retry-After", "2"}});
    shortWait.http->QueueResponse(200, kAnswer);
    EXPECT_TRUE(shortWait.Send(Question()).Ok());
    EXPECT_EQ(shortWait.sleeps, std::vector{milliseconds(2000)});

    Bench longWait(Source::ClaudeApi);
    QueueStatus(longWait, 429, {{"Retry-After", "60"}});
    EXPECT_EQ(longWait.Send(Question()).failure, Failure::RateLimited);
    EXPECT_TRUE(longWait.sleeps.empty());

    // A date, which this code doesn't read, leaves the usual wait.
    Bench dated(Source::ClaudeApi);
    QueueStatus(dated, 429, {{"retry-after", "Wed, 21 Oct 2026 07:28:00 GMT"}});
    dated.http->QueueResponse(200, kAnswer);
    EXPECT_TRUE(dated.Send(Question()).Ok());
    EXPECT_EQ(dated.sleeps, std::vector{milliseconds(250)});
}

TEST(ClaudeClientTest, DoesNotRetryWhenTheServiceSaysNotTo) {
    Bench bench(Source::ClaudeApi);
    QueueStatus(bench, 429, {{"X-Should-Retry", "false"}});

    EXPECT_EQ(bench.Send(Question()).failure, Failure::RateLimited);
    EXPECT_EQ(bench.http->GetRequestCount(), 1u);
}

TEST(ClaudeClientTest, AnAttemptNeverOutlivesTheDeadline) {
    Bench bench(Source::ClaudeApi);
    bench.http->QueueResponse(200, kAnswer);
    MessagesRequest request = Question();
    request.deadline = bench.now + milliseconds(2500);

    ASSERT_TRUE(bench.Send(request).Ok());

    EXPECT_EQ(bench.LastRequest().timeoutMilliseconds, 2500);
    EXPECT_EQ(bench.LastRequest().connectTimeoutMilliseconds, 2500);
}

TEST(ClaudeClientTest, FindingCredentialsCountsTowardsTheDeadline) {
    Bench bench(Source::Bedrock);
    bench.credentialLookupTakes = seconds(3);
    bench.http->QueueResponse(200, kAnswer);
    MessagesRequest request = Question();
    request.deadline = bench.now + seconds(5);

    ASSERT_TRUE(bench.Send(request).Ok());

    EXPECT_EQ(bench.LastRequest().timeoutMilliseconds, 2000);
    EXPECT_EQ(bench.LastRequest().connectTimeoutMilliseconds, 2000);
}

TEST(ClaudeClientTest, NothingIsSentWhenFindingCredentialsLeavesTooLittleTime) {
    Bench bench(Source::Bedrock);
    bench.credentialLookupTakes = milliseconds(4001);
    MessagesRequest request = Question();
    request.deadline = bench.now + seconds(5);

    const SendResult result = bench.Send(request);

    EXPECT_FALSE(result.Ok());
    EXPECT_EQ(result.failure, Failure::DeadlinePassed);
    EXPECT_EQ(bench.http->GetRequestCount(), 0u);
}

TEST(ClaudeClientTest, NothingIsSentAfterTheDeadline) {
    Bench bench(Source::ClaudeApi);
    MessagesRequest request = Question();
    request.deadline = bench.now - seconds(1);

    const SendResult result = bench.Send(request);

    EXPECT_EQ(result.failure, Failure::DeadlinePassed);
    EXPECT_EQ(result.attempts, 0);
    EXPECT_EQ(bench.http->GetRequestCount(), 0u);
}

TEST(ClaudeClientTest, RetriesOnlyWithinTheDeadline) {
    // The first attempt takes four seconds. With five allowed, the 250 ms wait
    // leaves too little for a second; with six there's room.
    for (const auto& [allowed, attempts] : std::map<int, size_t>{{5, 1}, {6, 2}}) {
        Bench bench(Source::ClaudeApi);
        bench.http->SetResponseHandler([&bench](const Http::HttpRequest&) {
            bench.now += seconds(4);
            Http::HttpResponse busy;
            busy.statusCode = 529;
            return busy;
        });
        MessagesRequest request = Question();
        request.deadline = bench.now + seconds(allowed);

        EXPECT_EQ(bench.Send(request).failure, Failure::Overloaded) << allowed;
        EXPECT_EQ(bench.http->GetRequestCount(), attempts) << allowed;
        if (attempts == 2) {
            EXPECT_EQ(bench.LastRequest().timeoutMilliseconds, 1750);
        }
    }
}

// Which sources have tool search, by the documentation's availability table.

TEST(ClaudeClientTest, ToolSearchIsOfferedEverywhereButBedrockRuntime) {
    const auto offers = [](Source source, BedrockService service) {
        Bench bench(source);
        bench.config.bedrockService = service;
        return HttpClaudeClient(bench.config, bench.http, nullptr).OffersToolSearch();
    };
    EXPECT_TRUE(offers(Source::ClaudeApi, BedrockService::Runtime));
    EXPECT_TRUE(offers(Source::ClaudePlatformAws, BedrockService::Runtime));
    EXPECT_TRUE(offers(Source::Bedrock, BedrockService::Mantle));
    // Documented there for InvokeModel only, which this client doesn't call.
    EXPECT_FALSE(offers(Source::Bedrock, BedrockService::Runtime));

    ClaudeConfig standIn;
    standIn.source = Source::StandIn;
    EXPECT_TRUE(MakeClaudeClient(standIn, Http::Test::MakeTestHttpClient())->OffersToolSearch());
}

TEST(ClaudeClientTest, ToolChangesAreOfferedWhereToolSearchIs) {
    const auto offers = [](Source source, BedrockService service) {
        Bench bench(source);
        bench.config.bedrockService = service;
        return HttpClaudeClient(bench.config, bench.http, nullptr).OffersToolChanges();
    };
    EXPECT_TRUE(offers(Source::ClaudeApi, BedrockService::Runtime));
    EXPECT_TRUE(offers(Source::ClaudePlatformAws, BedrockService::Runtime));
    EXPECT_TRUE(offers(Source::Bedrock, BedrockService::Mantle));
    EXPECT_FALSE(offers(Source::Bedrock, BedrockService::Runtime));
}

TEST(ClaudeClientTest, TheToolChangesBetaIsAskedForOnlyByARequestThatNeedsIt) {
    Bench bench(Source::ClaudeApi);
    bench.http->QueueResponse(200, kAnswer);
    ASSERT_TRUE(bench.Send(Question()).Ok());
    EXPECT_EQ(HeaderOf(bench.LastRequest(), "anthropic-beta"), "(none)");
    const std::string body = bench.LastRequest().body;

    MessagesRequest request = Question();
    request.toolChanges = true;
    bench.http->QueueResponse(200, kAnswer);
    ASSERT_TRUE(bench.Send(request).Ok());
    EXPECT_EQ(HeaderOf(bench.LastRequest(), "anthropic-beta"), "mid-conversation-tool-changes-2026-07-01");
    EXPECT_EQ(bench.LastRequest().body, body) << "the header is all it changes";

    // Signed with the rest where AWS checks a signature.
    Bench aws(Source::ClaudePlatformAws);
    aws.http->QueueResponse(200, kAnswer);
    ASSERT_TRUE(aws.Send(request).Ok());
    EXPECT_EQ(HeaderOf(aws.LastRequest(), "anthropic-beta"), "mid-conversation-tool-changes-2026-07-01");
    EXPECT_NE(HeaderOf(aws.LastRequest(), "Authorization").find("anthropic-beta"), std::string::npos);
}

// Choosing the client.

TEST(ClaudeClientTest, MakeClaudeClientFollowsTheSource) {
    auto http = Http::Test::MakeTestHttpClient();
    ClaudeConfig config;
    EXPECT_EQ(MakeClaudeClient(config, http), nullptr);

    config.source = Source::StandIn;
    EXPECT_NE(std::dynamic_pointer_cast<RulesClaude>(MakeClaudeClient(config, http)), nullptr);

    config.source = Source::ClaudeApi;
    config.model = "the-model";
    config.anthropicApiKey = "sk-ant-value";
    http->QueueResponse(200, kAnswer);
    const ClaudeClientPtr client = MakeClaudeClient(config, http);
    ASSERT_NE(client, nullptr);
    EXPECT_TRUE(client->Send(Question()).Ok());
    EXPECT_EQ(http->GetRequests().at(0).url, "https://api.anthropic.com/v1/messages");
}

}  // namespace
}  // namespace Claude
