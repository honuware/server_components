#include "leaked_password_checker.h"

#include <algorithm>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "leaked_password_checker_test_util.h"
#include "util/http/http_client_test_util.h"

namespace Auth {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

// SHA-1 of "password": 5BAA6 1E4C9B93F3F0682250B6CF8331B7EE68FD8.
constexpr const char* kPrefix = "5BAA6";
constexpr const char* kSuffix = "1E4C9B93F3F0682250B6CF8331B7EE68FD8";

bool AskWithBody(const std::string& body, std::string_view password = "password") {
    auto http = Http::Test::MakeTestHttpClient();
    http->QueueResponse(200, body);
    return PwnedPasswordsChecker(http).IsLeaked(password);
}

TEST(LeakedPasswordCheckerTest, SendsOnlyTheFirstFiveCharactersOfTheHash) {
    auto http = Http::Test::MakeTestHttpClient();
    http->QueueResponse(200, "");
    PwnedPasswordsChecker(http).IsLeaked("password");

    ASSERT_EQ(http->GetRequestCount(), 1u);
    const Http::HttpRequest& request = http->GetRequests()[0];
    EXPECT_EQ(request.method, "GET");
    EXPECT_EQ(request.url, std::string("https://api.pwnedpasswords.com/range/") + kPrefix);
    EXPECT_EQ(request.body, "");
    EXPECT_EQ(request.headers.size(), 2u);
    EXPECT_EQ(request.headers.at("Add-Padding"), "true");
    EXPECT_EQ(request.headers.at("User-Agent"), "honuware-server");
    EXPECT_EQ(request.timeoutMilliseconds, 2000);
    EXPECT_EQ(request.connectTimeoutMilliseconds, 2000);
    EXPECT_GT(request.maxResponseBytes, 0u);
}

TEST(LeakedPasswordCheckerTest, FindsTheRestOfTheHashOnAnyLine) {
    const std::string other = "0018A45C4D1DEF81644B54AB7F969B88D65:3";
    const std::string found = std::string(kSuffix) + ":10434004";
    EXPECT_TRUE(AskWithBody(found));
    EXPECT_TRUE(AskWithBody(found + "\r\n" + other));
    EXPECT_TRUE(AskWithBody(other + "\r\n" + found));
    EXPECT_TRUE(AskWithBody(other + "\r\n" + found + "\r\n"));
    EXPECT_TRUE(AskWithBody(std::string(kSuffix) + ":1"));
}

TEST(LeakedPasswordCheckerTest, APasswordThatIsNotListedIsNotLeaked) {
    EXPECT_FALSE(AskWithBody(""));
    EXPECT_FALSE(AskWithBody("0018A45C4D1DEF81644B54AB7F969B88D65:3\r\n"));
    EXPECT_FALSE(AskWithBody(std::string(kSuffix) + ":3", "Password")) << "another hash";
    EXPECT_FALSE(AskWithBody(std::string(kSuffix).substr(0, 34) + ":3"));
}

TEST(LeakedPasswordCheckerTest, APaddingLineIsNotALeak) {
    EXPECT_FALSE(AskWithBody(std::string(kSuffix) + ":0"));
    EXPECT_FALSE(AskWithBody(std::string(kSuffix) + ":0\r\n"));
    EXPECT_FALSE(AskWithBody(std::string(kSuffix) + ":"));
}

// What was logged while a checker over `http` was asked about "password".
std::string LogOfAFailure(const std::shared_ptr<Http::Test::TestHttpClient>& http) {
    testing::internal::CaptureStdout();
    EXPECT_FALSE(PwnedPasswordsChecker(http).IsLeaked("password"));
    return testing::internal::GetCapturedStdout();
}

void ExpectOneLineWithoutTheHash(const std::string& log, const std::string& reason) {
    EXPECT_EQ(std::count(log.begin(), log.end(), '\n'), 1) << log;
    EXPECT_THAT(log, HasSubstr(reason));
    EXPECT_THAT(log, Not(HasSubstr(kPrefix)));
    EXPECT_THAT(log, Not(HasSubstr(kSuffix)));
}

TEST(LeakedPasswordCheckerTest, AServiceThatTimesOutAllowsThePasswordAndLogsOneLine) {
    auto http = Http::Test::MakeTestHttpClient();
    // As the real client words some failures: with the address in it.
    http->QueueError("Timeout: https://api.pwnedpasswords.com/range/5BAA6");
    ExpectOneLineWithoutTheHash(LogOfAFailure(http), "reason=no_answer");
}

TEST(LeakedPasswordCheckerTest, AServiceThatRefusesAllowsThePasswordAndLogsOneLine) {
    auto http = Http::Test::MakeTestHttpClient();
    http->QueueResponse(503, std::string(kSuffix) + ":5");
    ExpectOneLineWithoutTheHash(LogOfAFailure(http), "reason=status_503");
}

TEST(LeakedPasswordCheckerTest, TheStandInAnswersFromItsListAndRemembersTheQuestions) {
    Auth::Test::StandInLeakedPasswordChecker standIn;
    standIn.leaked = { "leaked one" };
    int calls = 0;
    standIn.onAsked = [&calls]() { ++calls; };
    EXPECT_TRUE(standIn.IsLeaked("leaked one"));
    EXPECT_FALSE(standIn.IsLeaked("another"));
    EXPECT_EQ(calls, 2);
    EXPECT_THAT(standIn.asked, testing::ElementsAre("leaked one", "another"));
}

}  // namespace
}  // namespace Auth
