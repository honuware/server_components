#include "util/aws/aws_signature.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <gtest/gtest.h>

#include "util/clock.h"
#include "util/json_value.h"

namespace Aws {
namespace {

// 2026-12-22T20:00:00Z
constexpr int64_t kFixedTimeUs = 1797969600LL * 1000000;

std::filesystem::path SuiteFolder() {
    return std::filesystem::path(__FILE__).parent_path() / "aws_sig_v4_test_suite";
}

std::string ReadSuiteFile(const std::string& name, const std::string& file) {
    std::ifstream stream(SuiteFolder() / name / file, std::ios::in | std::ios::binary);
    EXPECT_TRUE(stream.is_open()) << name << "/" << file;
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

struct SuiteCase {
    SigningInput input;
    Credentials credentials;
};

// Reads a case's request.txt and context.json into what SignRequest takes.
SuiteCase LoadCase(const std::string& name) {
    SuiteCase loaded;
    const Json::Value context = Json::Value::FromText(ReadSuiteFile(name, "context.json"));
    const Json::Value& keys = context["credentials"];
    loaded.credentials.accessKeyId = keys["access_key_id"].Get<std::string>();
    loaded.credentials.secretAccessKey = keys["secret_access_key"].Get<std::string>();
    const Json::Value* token = nullptr;
    if (keys.HasChild("token", &token)) {
        loaded.credentials.sessionToken = token->Get<std::string>();
    }
    loaded.input.region = context["region"].Get<std::string>();
    loaded.input.service = context["service"].Get<std::string>();
    loaded.input.timeUs = Util::ParseIso8601Us(context["timestamp"].Get<std::string>()).value();

    const std::string request = ReadSuiteFile(name, "request.txt");
    const size_t blank = request.find("\n\n");
    std::istringstream head(request.substr(0, blank));
    if (blank != std::string::npos) loaded.input.body = request.substr(blank + 2);

    std::string line;
    std::getline(head, line);
    const size_t methodEnd = line.find(' ');
    const size_t targetEnd = line.rfind(" HTTP/1.1");
    loaded.input.method = line.substr(0, methodEnd);
    const std::string target = line.substr(methodEnd + 1, targetEnd - methodEnd - 1);
    while (std::getline(head, line)) {
        if (line.empty()) continue;
        if (line[0] == ' ') {
            // A header value that goes on over the next line.
            loaded.input.headers.back().second += "\n" + line;
            continue;
        }
        const size_t colon = line.find(':');
        loaded.input.headers.emplace_back(line.substr(0, colon), line.substr(colon + 1));
        if (loaded.input.headers.back().first == "Host") {
            loaded.input.url = "https://" + loaded.input.headers.back().second + target;
        }
    }
    if (context["sign_body"].Get<bool>()) {
        loaded.input.headers.emplace_back("x-amz-content-sha256", Sha256Hex(loaded.input.body));
    }
    return loaded;
}

// AWS's published cases, their files unchanged (see the folder's README.md).
TEST(AwsSignatureTest, MatchesEveryPublishedTestSuiteCase) {
    const std::vector<std::string> names = {
        "get-header-key-duplicate", "get-header-value-multiline", "get-header-value-order",
        "get-header-value-trim", "get-relative-normalized", "get-relative-relative-normalized",
        "get-slash-dot-slash-normalized", "get-slash-normalized",
        "get-slash-pointless-dot-normalized", "get-slashes-normalized", "get-space-normalized",
        "get-unreserved", "get-utf8", "get-vanilla", "get-vanilla-empty-query-key",
        "get-vanilla-query", "get-vanilla-query-order-encoded",
        "get-vanilla-query-order-key-case", "get-vanilla-query-unreserved",
        "get-vanilla-utf8-query", "get-vanilla-with-session-token", "post-header-key-case",
        "post-header-key-sort", "post-header-value-case", "post-sts-header-before",
        "post-vanilla", "post-vanilla-empty-query-value", "post-vanilla-query",
        "post-x-www-form-urlencoded", "post-x-www-form-urlencoded-parameters",
    };
    size_t folders = 0;
    for (const auto& entry : std::filesystem::directory_iterator(SuiteFolder())) {
        if (entry.is_directory()) ++folders;
    }
    EXPECT_EQ(folders, names.size()) << "a case in the folder isn't in this list";

    for (const std::string& name : names) {
        SCOPED_TRACE(name);
        const SuiteCase suiteCase = LoadCase(name);
        const SigningResult result = SignRequest(suiteCase.input, suiteCase.credentials);
        EXPECT_EQ(result.canonicalRequest, ReadSuiteFile(name, "header-canonical-request.txt"));
        EXPECT_EQ(result.stringToSign, ReadSuiteFile(name, "header-string-to-sign.txt"));
        EXPECT_EQ(result.signature, ReadSuiteFile(name, "header-signature.txt"));
    }
}

TEST(AwsSignatureTest, GivesTheHeadersToAdd) {
    const SuiteCase suiteCase = LoadCase("get-vanilla-with-session-token");
    const SigningResult result = SignRequest(suiteCase.input, suiteCase.credentials);
    ASSERT_EQ(result.headers.size(), 3u);
    EXPECT_EQ(result.headers.at("x-amz-date"), "20150830T123600Z");
    EXPECT_EQ(result.headers.at("x-amz-security-token"), suiteCase.credentials.sessionToken);
    EXPECT_EQ(result.headers.at("Authorization"),
        "AWS4-HMAC-SHA256 Credential=AKIDEXAMPLE/20150830/us-east-1/service/aws4_request, "
        "SignedHeaders=host;x-amz-date;x-amz-security-token, "
        "Signature=07ec1639c89043aa0e3e2de82b96708f198cceab042d4a97044c66dd9f74e7f8");
}

TEST(AwsSignatureTest, ALongLivedKeySendsNoSecurityToken) {
    const SuiteCase suiteCase = LoadCase("get-vanilla");
    const SigningResult result = SignRequest(suiteCase.input, suiteCase.credentials);
    EXPECT_EQ(result.headers.count("x-amz-security-token"), 0u);
    EXPECT_EQ(result.headers.size(), 2u);
}

SigningInput BedrockInput(const std::string& host, const std::string& service) {
    SigningInput input;
    input.method = "POST";
    input.url = "https://" + host + "/anthropic/v1/messages";
    input.headers = {
        {"content-type", "application/json"}, {"anthropic-version", "2026-10-21"}};
    input.body = R"({"model":"m","max_tokens":1})";
    input.region = "us-west-2";
    input.service = service;
    input.timeUs = kFixedTimeUs;
    return input;
}

// The two expected signatures were worked out separately, with Python's hashlib
// and hmac.
TEST(AwsSignatureTest, SignsARequestToBedrockRuntime) {
    const Credentials credentials{
        "AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", "EXAMPLESESSIONTOKEN", {}};
    const SigningResult result = SignRequest(
        BedrockInput("bedrock-runtime.us-west-2.amazonaws.com", "bedrock"), credentials);
    EXPECT_EQ(result.headers.at("Authorization"),
        "AWS4-HMAC-SHA256 Credential=AKIDEXAMPLE/20261222/us-west-2/bedrock/aws4_request, "
        "SignedHeaders=anthropic-version;content-type;host;x-amz-date;x-amz-security-token, "
        "Signature=1e189addd34f9733d6af2b2aa526a7104a43d609939cb5ae0bf0274a395ca7a8");
}

TEST(AwsSignatureTest, SignsARequestToBedrockMantle) {
    const Credentials credentials{
        "AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", "", {}};
    const SigningResult result = SignRequest(
        BedrockInput("bedrock-mantle.us-west-2.api.aws", "bedrock-mantle"), credentials);
    EXPECT_EQ(result.headers.at("Authorization"),
        "AWS4-HMAC-SHA256 "
        "Credential=AKIDEXAMPLE/20261222/us-west-2/bedrock-mantle/aws4_request, "
        "SignedHeaders=anthropic-version;content-type;host;x-amz-date, "
        "Signature=66d03305f4d59bf13161c38e3fe881a5c8d465328ca7b6430dc1c87a5b5d54ad");
}

TEST(AwsSignatureTest, EncodesAnAlreadyEncodedPathAgain) {
    SigningInput input = BedrockInput("example.com", "bedrock");
    input.url = "https://example.com/model/a%3Ab/invoke";
    const SigningResult result = SignRequest(input, {"id", "secret", "", {}});
    EXPECT_EQ(result.canonicalRequest.find("POST\n/model/a%253Ab/invoke\n"), 0u)
        << result.canonicalRequest;
}

TEST(AwsSignatureTest, RefusesAUrlWithNoSchemeOrHost) {
    SigningInput input = BedrockInput("example.com", "bedrock");
    input.url = "example.com/path";
    EXPECT_THROW(SignRequest(input, {}), std::invalid_argument);
    input.url = "https:///path";
    EXPECT_THROW(SignRequest(input, {}), std::invalid_argument);
}

TEST(AwsSignatureTest, Sha256HexMatchesAKnownDigest) {
    EXPECT_EQ(Sha256Hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(
        Sha256Hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

}  // namespace
}  // namespace Aws
