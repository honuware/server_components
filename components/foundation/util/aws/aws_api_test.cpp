#include "aws_api.h"

#include <gtest/gtest.h>

#include "util/aws/aws_client_test_util.h"

namespace Aws {
namespace {

using std::chrono::milliseconds;

AwsApi MakeApi(Testing::Wire& wire) {
    return AwsApi({"route53.amazonaws.com", "route53", "us-east-1"}, wire.http,
        wire.Credentials(), wire.Hooks());
}

std::optional<AwsError> ErrorOf(Testing::Wire& wire) {
    AwsApi api = MakeApi(wire);
    try {
        api.Call("GET", "/thing");
    } catch (const AwsError& error) {
        return error;
    }
    return std::nullopt;
}

TEST(AwsApiTest, SignsWhatItSends) {
    Testing::Wire wire;
    wire.Answer(200, "<Ok/>");
    EXPECT_EQ(MakeApi(wire).Call("PUT", "/thing?a=b", "<Body/>", {{"if-match", "E1"}}).body,
        "<Ok/>");
    const Http::HttpRequest& request = wire.Request();
    EXPECT_EQ(request.method, "PUT");
    EXPECT_EQ(request.url, "https://route53.amazonaws.com/thing?a=b");
    EXPECT_EQ(request.headers.at("if-match"), "E1");
    EXPECT_EQ(request.headers.at("content-type"), "application/xml");
    const std::string& authorization = request.headers.at("Authorization");
    EXPECT_NE(authorization.find("/us-east-1/route53/aws4_request"), std::string::npos);
    EXPECT_NE(authorization.find("if-match"), std::string::npos);
    EXPECT_TRUE(request.webOnly);
    EXPECT_GT(request.timeoutMilliseconds, 0);
}

TEST(AwsApiTest, AsksAgainAfterLongerAndLongerWaits) {
    Testing::Wire wire;
    wire.AnswerError(400, "Throttling", "Rate exceeded");  // as Route 53 says it
    wire.Answer(503, "");
    wire.http->QueueError("connection reset");
    wire.Answer(200, "<Ok/>");
    EXPECT_FALSE(ErrorOf(wire).has_value());
    EXPECT_EQ(wire.waits,
        (std::vector<milliseconds>{milliseconds(500), milliseconds(1000), milliseconds(2000)}));
}

TEST(AwsApiTest, GivesUpAfterFourTries) {
    Testing::Wire wire;
    for (int i = 0; i < 4; ++i) {
        wire.AnswerError(429, "TooManyRequestsException", "Slow down");
    }
    const auto error = ErrorOf(wire);
    ASSERT_TRUE(error.has_value());
    EXPECT_TRUE(error->MayPass());
    EXPECT_STREQ(error->what(), "Slow down");
    EXPECT_EQ(wire.http->GetRequestCount(), 4u);
}

TEST(AwsApiTest, ARefusalIsNotAskedAgainAndKeepsAwssOwnWords) {
    Testing::Wire wire;
    wire.AnswerError(403, "AccessDenied", "User is not authorized to perform: route53:GetChange");
    const auto error = ErrorOf(wire);
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->GetKind(), AwsError::Kind::Refused);
    EXPECT_FALSE(error->MayPass());
    EXPECT_EQ(error->StatusCode(), 403);
    EXPECT_EQ(error->Code(), "AccessDenied");
    EXPECT_STREQ(error->what(), "User is not authorized to perform: route53:GetChange");
    EXPECT_EQ(wire.http->GetRequestCount(), 1u);
    EXPECT_TRUE(wire.waits.empty());
}

TEST(AwsApiTest, TellsTheKindsOfErrorApart) {
    const auto kind = [](int status, const std::string& code) {
        Testing::Wire wire;
        wire.AnswerError(status, code, "x");
        return ErrorOf(wire)->GetKind();
    };
    EXPECT_EQ(kind(404, "EntityNotFound"), AwsError::Kind::NotFound);
    EXPECT_EQ(kind(409, "EntityAlreadyExists"), AwsError::Kind::AlreadyExists);
    EXPECT_EQ(kind(409, "HostedZoneAlreadyExists"), AwsError::Kind::AlreadyExists);
    EXPECT_EQ(kind(409, "CNAMEAlreadyExists"), AwsError::Kind::Refused);
    EXPECT_EQ(kind(412, "PreconditionFailed"), AwsError::Kind::Stale);
    EXPECT_EQ(kind(400, "PriorRequestNotComplete"), AwsError::Kind::Stale);
    EXPECT_EQ(kind(400, "InvalidArgument"), AwsError::Kind::Refused);
}

TEST(AwsApiTest, ReadsRoute53sListOfWhatIsWrongWithABatch) {
    Testing::Wire wire;
    wire.Answer(400, "<InvalidChangeBatch><Messages><Message>First.</Message>"
                     "<Message>Second.</Message></Messages></InvalidChangeBatch>");
    const auto error = ErrorOf(wire);
    EXPECT_EQ(error->Code(), "InvalidChangeBatch");
    EXPECT_STREQ(error->what(), "First. Second.");
}

TEST(AwsApiTest, NoErrorHoldsACredential) {
    Testing::Wire wire;
    wire.AnswerError(403, "SignatureDoesNotMatch",
        std::string("AKIDEXAMPLE signed with ") + Testing::kSecretKey);
    EXPECT_STREQ(ErrorOf(wire)->what(), "[removed] signed with [removed]");
}

TEST(AwsApiTest, NoCredentialsMayPass) {
    Testing::Wire wire;
    CredentialChain::Hooks none;
    none.environment = [](const std::string& name) -> std::optional<std::string> {
        return name == "AWS_EC2_METADATA_DISABLED" ? std::optional<std::string>("true")
                                                   : std::nullopt;
    };
    none.readFile = [](const std::string&) { return std::optional<std::string>(); };
    AwsApi api({"route53.amazonaws.com", "route53", "us-east-1"}, wire.http,
        std::make_shared<CredentialChain>(wire.http, none), wire.Hooks());
    try {
        api.Call("GET", "/thing");
        FAIL() << "nothing signed it";
    } catch (const AwsError& error) {
        EXPECT_EQ(error.Code(), "NoCredentials");
        EXPECT_TRUE(error.MayPass());
    }
    EXPECT_EQ(wire.http->GetRequestCount(), 0u);
}

TEST(AwsApiTest, FindsAHeaderWhateverItsCase) {
    Http::HttpResponse response;
    response.headers["ETag"] = "E1";
    EXPECT_EQ(HeaderOf(response, "etag"), "E1");
    EXPECT_EQ(HeaderOf(response, "location"), "");
}

}  // namespace
}  // namespace Aws
