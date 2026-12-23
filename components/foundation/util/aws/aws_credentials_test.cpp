#include "util/aws/aws_credentials.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

#include "util/http/http_client_test_util.h"

namespace Aws {
namespace {

constexpr int64_t kSecondUs = 1000000;
constexpr int64_t kNowUs = 1797969600LL * kSecondUs;  // 2026-12-22T20:00:00Z
constexpr const char* kInOneHour = "2026-12-22T21:00:00Z";
constexpr const char* kInSevenHours = "2026-12-23T03:00:00Z";

constexpr const char* kTokenUrl = "http://169.254.169.254/latest/api/token";
constexpr const char* kRolesUrl =
    "http://169.254.169.254/latest/meta-data/iam/security-credentials/";

std::string TemporaryJson(const std::string& id, const std::string& expiration) {
    return R"({"Code":"Success","AccessKeyId":")" + id + R"(","SecretAccessKey":"SECRET-)" + id
        + R"(","Token":"SESSION-)" + id + R"(","Expiration":")" + expiration + R"("})";
}

Http::HttpResponse Answer(int status, const std::string& body) {
    Http::HttpResponse response;
    response.statusCode = status;
    response.body = body;
    return response;
}

// A machine whose environment, files, clock and network the test sets.
struct Machine {
    std::map<std::string, std::string> environment;
    std::map<std::string, std::string> files;
    int64_t nowUs = kNowUs;
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();

    std::unique_ptr<CredentialChain> Chain() {
        CredentialChain::Hooks hooks;
        hooks.environment = [this](const std::string& name) -> std::optional<std::string> {
            const auto it = environment.find(name);
            if (it == environment.end()) return std::nullopt;
            return it->second;
        };
        hooks.readFile = [this](const std::string& path) -> std::optional<std::string> {
            const auto it = files.find(path);
            if (it == files.end()) return std::nullopt;
            return it->second;
        };
        hooks.nowUs = [this] { return nowUs; };
        return std::make_unique<CredentialChain>(http, hooks);
    }

    void GiveEnvironmentKeys() {
        environment["AWS_ACCESS_KEY_ID"] = "ENVID";
        environment["AWS_SECRET_ACCESS_KEY"] = "ENVSECRET";
    }
    void GiveFile() {
        environment["HOME"] = "/home/me";
        files["/home/me/.aws/credentials"] =
            "# a comment\n[default]\naws_access_key_id = FILEID\naws_secret_access_key=FILESECRET\n"
            "\n[dev]\r\naws_access_key_id = DEVID\r\naws_secret_access_key = DEV/SECRET=\r\n"
            "aws_session_token = DEVTOKEN\r\n[empty]\nregion = us-west-2\n";
    }
    void GiveContainer() {
        environment["AWS_CONTAINER_CREDENTIALS_RELATIVE_URI"] = "/v2/credentials/abc";
    }
    void AnswerInstance(const std::string& expiration) {
        http->QueueResponse(200, "METADATATOKEN");
        http->QueueResponse(200, "server-role\n");
        http->QueueResponse(200, TemporaryJson("EC2ID", expiration));
    }
};

TEST(AwsCredentialsTest, ReadsEnvironmentVariables) {
    Machine machine;
    machine.GiveEnvironmentKeys();
    machine.environment["AWS_SESSION_TOKEN"] = "ENVTOKEN";
    const CredentialsResult result = machine.Chain()->Get();
    ASSERT_TRUE(result.credentials) << result.error;
    EXPECT_EQ(result.source, "environment variables");
    EXPECT_EQ(result.credentials->accessKeyId, "ENVID");
    EXPECT_EQ(result.credentials->secretAccessKey, "ENVSECRET");
    EXPECT_EQ(result.credentials->sessionToken, "ENVTOKEN");
    EXPECT_FALSE(result.credentials->expiresAtUs);
    EXPECT_EQ(machine.http->GetRequestCount(), 0u);
}

TEST(AwsCredentialsTest, ReadsTheProfileAwsProfileNames) {
    Machine machine;
    machine.GiveFile();
    machine.environment["AWS_PROFILE"] = "dev";
    const CredentialsResult result = machine.Chain()->Get();
    ASSERT_TRUE(result.credentials) << result.error;
    EXPECT_EQ(result.source, "shared credentials file");
    EXPECT_EQ(result.credentials->accessKeyId, "DEVID");
    EXPECT_EQ(result.credentials->secretAccessKey, "DEV/SECRET=");
    EXPECT_EQ(result.credentials->sessionToken, "DEVTOKEN");
    EXPECT_EQ(machine.http->GetRequestCount(), 0u);
}

TEST(AwsCredentialsTest, ReadsTheDefaultProfileAndANamedFile) {
    Machine machine;
    machine.GiveFile();
    EXPECT_EQ(machine.Chain()->Get().credentials.value().accessKeyId, "FILEID");

    machine.environment["AWS_SHARED_CREDENTIALS_FILE"] = "/etc/keys";
    machine.files["/etc/keys"] =
        "[default]\naws_access_key_id=OTHERID\naws_secret_access_key=OTHERSECRET\n";
    EXPECT_EQ(machine.Chain()->Get().credentials.value().accessKeyId, "OTHERID");
}

// The file doesn't say when a session token expires, so only a new look at it
// finds the keys that replace it.
TEST(AwsCredentialsTest, UsesNewKeysAsSoonAsTheFileHasThem) {
    Machine machine;
    machine.GiveFile();
    machine.environment["AWS_PROFILE"] = "dev";
    auto chain = machine.Chain();
    ASSERT_EQ(chain->Get().credentials.value().accessKeyId, "DEVID");

    std::string& file = machine.files["/home/me/.aws/credentials"];
    file = "[dev]\naws_access_key_id = NEWID\naws_secret_access_key = NEWSECRET\n"
           "aws_session_token = NEWTOKEN\n";
    const CredentialsResult renewed = chain->Get();
    ASSERT_TRUE(renewed.credentials) << renewed.error;
    EXPECT_EQ(renewed.source, "shared credentials file");
    EXPECT_EQ(renewed.credentials->accessKeyId, "NEWID");
    EXPECT_EQ(renewed.credentials->secretAccessKey, "NEWSECRET");
    EXPECT_EQ(renewed.credentials->sessionToken, "NEWTOKEN");

    // Read while its token was still being written, then whole.
    file = "[dev]\naws_access_key_id = THIRDID\naws_secret_access_key = THIRDSECRET\n";
    EXPECT_EQ(chain->Get().credentials.value().sessionToken, "");
    file += "aws_session_token = THIRDTOKEN\n";
    EXPECT_EQ(chain->Get().credentials.value().sessionToken, "THIRDTOKEN");
}

TEST(AwsCredentialsTest, KeepsTheFilesKeysWhileItCannotBeRead) {
    Machine machine;
    machine.GiveFile();
    machine.environment["AWS_PROFILE"] = "dev";
    auto chain = machine.Chain();
    ASSERT_TRUE(chain->Get().credentials);

    for (const char* unusable : {"", "[dev]\n"}) {
        machine.files["/home/me/.aws/credentials"] = unusable;
        EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "DEVID") << unusable;
    }
    machine.files.clear();
    EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "DEVID");
    // It didn't go on to the container or the instance for someone else's keys.
    EXPECT_EQ(machine.http->GetRequestCount(), 0u);
}

TEST(AwsCredentialsTest, ReadsContainerCredentials) {
    Machine machine;
    machine.GiveContainer();
    machine.http->QueueResponse(200, TemporaryJson("ECSID", kInOneHour));
    const CredentialsResult result = machine.Chain()->Get();
    ASSERT_TRUE(result.credentials) << result.error;
    EXPECT_EQ(result.source, "container credentials");
    EXPECT_EQ(result.credentials->accessKeyId, "ECSID");
    EXPECT_EQ(result.credentials->sessionToken, "SESSION-ECSID");
    EXPECT_EQ(result.credentials->expiresAtUs, kNowUs + 3600 * kSecondUs);
    ASSERT_EQ(machine.http->GetRequestCount(), 1u);
    const Http::HttpRequest& request = machine.http->GetRequests()[0];
    EXPECT_EQ(request.url, "http://169.254.170.2/v2/credentials/abc");
    EXPECT_EQ(request.method, "GET");
    EXPECT_FALSE(request.webOnly);
    EXPECT_EQ(request.timeoutMilliseconds, 1000);
}

TEST(AwsCredentialsTest, SendsTheContainerTokenOnlyToALocalOrHttpsAddress) {
    Machine machine;
    machine.environment["AWS_EC2_METADATA_DISABLED"] = "true";
    machine.environment["AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE"] = "/token";
    machine.files["/token"] = "CONTAINERTOKEN\n";
    machine.http->SetResponseHandler([](const Http::HttpRequest&) {
        return Answer(200, TemporaryJson("EKSID", kInOneHour));
    });
    for (const std::string good : {"http://169.254.170.23/v1/credentials",
             "http://localhost:1234/creds", "https://example.com/creds"}) {
        machine.environment["AWS_CONTAINER_CREDENTIALS_FULL_URI"] = good;
        machine.http->ClearRequests();
        EXPECT_TRUE(machine.Chain()->Get().credentials) << good;
        ASSERT_EQ(machine.http->GetRequestCount(), 1u) << good;
        EXPECT_EQ(machine.http->GetRequests()[0].headers.at("Authorization"), "CONTAINERTOKEN");
    }
    for (const std::string bad : {"http://example.com/creds", "http://localhost@example.com/creds",
             "http://169.254.170.2.example.com/", "file:///creds"}) {
        machine.environment["AWS_CONTAINER_CREDENTIALS_FULL_URI"] = bad;
        machine.http->ClearRequests();
        EXPECT_FALSE(machine.Chain()->Get().credentials) << bad;
        EXPECT_EQ(machine.http->GetRequestCount(), 0u) << bad;
    }
}

TEST(AwsCredentialsTest, ReadsInstanceMetadataWithASixHourToken) {
    Machine machine;
    machine.AnswerInstance(kInSevenHours);
    const CredentialsResult result = machine.Chain()->Get();
    ASSERT_TRUE(result.credentials) << result.error;
    EXPECT_EQ(result.source, "EC2 instance metadata");
    EXPECT_EQ(result.credentials->accessKeyId, "EC2ID");
    const Http::Test::RequestList& requests = machine.http->GetRequests();
    ASSERT_EQ(requests.size(), 3u);
    EXPECT_EQ(requests[0].method, "PUT");
    EXPECT_EQ(requests[0].url, kTokenUrl);
    EXPECT_EQ(requests[0].headers.at("X-aws-ec2-metadata-token-ttl-seconds"), "21600");
    EXPECT_EQ(requests[1].url, kRolesUrl);
    EXPECT_EQ(requests[2].url, std::string(kRolesUrl) + "server-role");
    for (const Http::HttpRequest& request : requests) {
        EXPECT_EQ(request.timeoutMilliseconds, 1000);
        EXPECT_EQ(request.connectTimeoutMilliseconds, 1000);
        EXPECT_FALSE(request.webOnly);
    }
    EXPECT_EQ(requests[1].headers.at("X-aws-ec2-metadata-token"), "METADATATOKEN");
    EXPECT_EQ(requests[2].headers.at("X-aws-ec2-metadata-token"), "METADATATOKEN");
}

TEST(AwsCredentialsTest, TheFirstSourceThatHasThemWins) {
    Machine machine;
    machine.GiveEnvironmentKeys();
    machine.GiveFile();
    machine.GiveContainer();
    machine.http->SetResponseHandler([](const Http::HttpRequest& request) {
        if (request.url == kTokenUrl) return Answer(200, "METADATATOKEN");
        if (request.url == kRolesUrl) return Answer(200, "server-role");
        const bool container = request.url.find("169.254.170.2") != std::string::npos;
        return Answer(200, TemporaryJson(container ? "ECSID" : "EC2ID", kInOneHour));
    });
    EXPECT_EQ(machine.Chain()->Get().credentials.value().accessKeyId, "ENVID");
    machine.environment.erase("AWS_SECRET_ACCESS_KEY");
    EXPECT_EQ(machine.Chain()->Get().credentials.value().accessKeyId, "FILEID");
    machine.files.clear();
    EXPECT_EQ(machine.Chain()->Get().credentials.value().accessKeyId, "ECSID");
    machine.environment.erase("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI");
    EXPECT_EQ(machine.Chain()->Get().credentials.value().accessKeyId, "EC2ID");
}

TEST(AwsCredentialsTest, KeepsThemUntilFiveMinutesBeforeTheyExpire) {
    Machine machine;
    machine.AnswerInstance(kInOneHour);
    auto chain = machine.Chain();
    ASSERT_TRUE(chain->Get().credentials);

    machine.nowUs = kNowUs + 55 * 60 * kSecondUs - 1;
    EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "EC2ID");
    EXPECT_EQ(machine.http->GetRequestCount(), 3u);

    machine.nowUs = kNowUs + 55 * 60 * kSecondUs;
    machine.http->QueueResponse(200, "server-role");
    machine.http->QueueResponse(200, TemporaryJson("NEWID", kInSevenHours));
    EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "NEWID");
    // The metadata token still had five hours: no new one.
    EXPECT_EQ(machine.http->GetRequestCount(), 5u);
}

TEST(AwsCredentialsTest, AsksForANewMetadataTokenWhenItsSixHoursAreUp) {
    Machine machine;
    machine.AnswerInstance(kInSevenHours);
    auto chain = machine.Chain();
    ASSERT_TRUE(chain->Get().credentials);
    machine.nowUs = kNowUs + 7 * 3600 * kSecondUs;
    machine.http->ClearRequests();
    machine.http->QueueResponse(200, "TOKENTWO");
    machine.http->QueueResponse(200, "server-role");
    machine.http->QueueResponse(200, TemporaryJson("NEWID", "2026-12-23T09:00:00Z"));
    EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "NEWID");
    ASSERT_EQ(machine.http->GetRequestCount(), 3u);
    EXPECT_EQ(machine.http->GetRequests()[0].method, "PUT");
    EXPECT_EQ(
        machine.http->GetRequests()[2].headers.at("X-aws-ec2-metadata-token"), "TOKENTWO");
}

TEST(AwsCredentialsTest, AsksForANewMetadataTokenWhenTheOldOneIsRefused) {
    Machine machine;
    machine.AnswerInstance(kInOneHour);
    auto chain = machine.Chain();
    ASSERT_TRUE(chain->Get().credentials);
    machine.nowUs = kNowUs + 56 * 60 * kSecondUs;
    machine.http->ClearRequests();
    machine.http->QueueResponse(401, "");
    machine.http->QueueResponse(200, "TOKENTWO");
    machine.http->QueueResponse(200, "server-role");
    machine.http->QueueResponse(200, TemporaryJson("NEWID", kInSevenHours));
    EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "NEWID");
    ASSERT_EQ(machine.http->GetRequestCount(), 4u);
    EXPECT_EQ(
        machine.http->GetRequests()[2].headers.at("X-aws-ec2-metadata-token"), "TOKENTWO");
}

TEST(AwsCredentialsTest, KeepsTheCurrentOnesWhenARefreshFailsUntilTheyExpire) {
    Machine machine;
    machine.AnswerInstance(kInOneHour);
    auto chain = machine.Chain();
    ASSERT_TRUE(chain->Get().credentials);
    machine.nowUs = kNowUs + 56 * 60 * kSecondUs;
    machine.http->QueueError("CURL error: Timeout was reached");
    EXPECT_EQ(chain->Get().credentials.value().accessKeyId, "EC2ID");
    machine.nowUs = kNowUs + 60 * 60 * kSecondUs;
    machine.http->QueueError("CURL error: Timeout was reached");
    const CredentialsResult result = chain->Get();
    EXPECT_FALSE(result.credentials);
    EXPECT_NE(result.error.find("no AWS credentials found"), std::string::npos);
}

// What a container sees when the instance's hop limit is still 1.
TEST(AwsCredentialsTest, ATimeoutSaysNoCredentialsWereFoundAndWhy) {
    Machine machine;
    machine.GiveFile();
    machine.environment["AWS_PROFILE"] = "missing";
    machine.http->QueueError("CURL error: Timeout was reached");
    const CredentialsResult result = machine.Chain()->Get();
    EXPECT_FALSE(result.credentials);
    EXPECT_EQ(result.error,
        "no AWS credentials found (environment variables: AWS_ACCESS_KEY_ID and "
        "AWS_SECRET_ACCESS_KEY aren't both set; shared credentials file: "
        "/home/me/.aws/credentials has no profile 'missing'; container credentials: not in a "
        "container that gives any; EC2 instance metadata: CURL error: Timeout was reached)");
}

TEST(AwsCredentialsTest, SaysWhyEachUnusableAnswerWasRefused) {
    const auto errorFor = [](int status, const std::string& body) {
        Machine machine;
        machine.GiveContainer();
        machine.environment["AWS_EC2_METADATA_DISABLED"] = "true";
        machine.http->QueueResponse(status, body);
        return machine.Chain()->Get().error;
    };
    EXPECT_NE(errorFor(500, "oops").find("it answered HTTP 500"), std::string::npos);
    EXPECT_NE(errorFor(200, "<html>").find("isn't JSON"), std::string::npos);
    EXPECT_NE(errorFor(200, TemporaryJson("X", "soon")).find("missing"), std::string::npos);
    EXPECT_NE(errorFor(200, "{}").find("AWS_EC2_METADATA_DISABLED"), std::string::npos);

    Machine noRole;
    noRole.http->QueueResponse(200, "METADATATOKEN");
    noRole.http->QueueResponse(404, "");
    EXPECT_NE(noRole.Chain()->Get().error.find("this instance has no role"), std::string::npos);

    Machine noKeys;
    noKeys.GiveFile();
    noKeys.environment["AWS_PROFILE"] = "empty";
    noKeys.environment["AWS_EC2_METADATA_DISABLED"] = "true";
    EXPECT_NE(noKeys.Chain()->Get().error.find("has no key pair"), std::string::npos);
}

TEST(AwsCredentialsTest, ThreadsShareOneRefresh) {
    Machine machine;
    std::atomic<int> calls{0};
    // The chain asks for one thing at a time, so the test client is never used
    // from two threads at once.
    machine.http->SetResponseHandler([&](const Http::HttpRequest& request) {
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (request.url == kTokenUrl) return Answer(200, "METADATATOKEN");
        if (request.url == kRolesUrl) return Answer(200, "server-role");
        return Answer(200, TemporaryJson("EC2ID", kInOneHour));
    });
    auto chain = machine.Chain();
    std::atomic<int> found{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&] {
            const CredentialsResult result = chain->Get();
            if (result.credentials && result.credentials->accessKeyId == "EC2ID") ++found;
        });
    }
    for (std::thread& thread : threads) thread.join();
    EXPECT_EQ(found, 8);
    EXPECT_EQ(calls, 3);
}

TEST(AwsCredentialsTest, NoSecretReachesTheLog) {
    testing::internal::CaptureStdout();
    {
        Machine machine;
        machine.AnswerInstance(kInOneHour);
        auto chain = machine.Chain();
        chain->Get();
        // A refresh that fails with the old ones still good, then with none left.
        machine.nowUs = kNowUs + 56 * 60 * kSecondUs;
        machine.http->QueueResponse(200, "server-role");
        machine.http->QueueResponse(200, TemporaryJson("EC2ID", "never"));
        chain->Get();
        machine.nowUs = kNowUs + 61 * 60 * kSecondUs;
        machine.http->QueueResponse(500, TemporaryJson("EC2ID", kInOneHour));
        chain->Get();

        Machine keys;
        keys.GiveEnvironmentKeys();
        keys.environment["AWS_SESSION_TOKEN"] = "ENVTOKEN";
        keys.Chain()->Get();
        Machine file;
        file.GiveFile();
        auto fileChain = file.Chain();
        fileChain->Get();
        // New keys in the file, then no file.
        file.files["/home/me/.aws/credentials"] =
            "[default]\naws_access_key_id=RENEWEDID\naws_secret_access_key=RENEWEDSECRET\n"
            "aws_session_token=RENEWEDTOKEN\n";
        fileChain->Get();
        file.files.clear();
        fileChain->Get();
    }
    const std::string log = testing::internal::GetCapturedStdout();
    EXPECT_NE(log.find("event=found source=\"EC2 instance metadata\""), std::string::npos) << log;
    EXPECT_NE(log.find("event=refresh_failed"), std::string::npos) << log;
    EXPECT_NE(log.find("event=not_found"), std::string::npos) << log;
    for (const char* secret : {"SECRET", "SESSION-", "METADATATOKEN", "ENVTOKEN", "EC2ID",
             "ENVID", "FILEID", "RENEWEDID", "RENEWEDTOKEN"}) {
        // The error names the variables, which aren't secrets.
        std::string text = log;
        const std::string name = "AWS_SECRET_ACCESS_KEY";
        for (size_t at; (at = text.find(name)) != std::string::npos;) text.erase(at, name.size());
        EXPECT_EQ(text.find(secret), std::string::npos) << secret << " in " << log;
    }
}

// The constructor a server uses: its own environment, files and clock.
TEST(AwsCredentialsTest, WithoutHooksNeverThrows) {
    auto http = Http::Test::MakeTestHttpClient();
    http->SetResponseHandler([](const Http::HttpRequest&) -> Http::HttpResponse {
        throw std::runtime_error("CURL error: Couldn't connect to server");
    });
    CredentialChain chain(http);
    const CredentialsResult result = chain.Get();
    EXPECT_NE(result.credentials.has_value(), !result.error.empty());
}

}  // namespace
}  // namespace Aws
