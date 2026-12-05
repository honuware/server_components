#include "business_logic/branding/page_shell_source.h"

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "util/http/http_client_test_util.h"

#ifdef _WIN32
#include <stdlib.h>
#endif

namespace Branding {
namespace {

constexpr const char* kUrl = "https://studio.test/shell/index.html";
const std::string kShellA = "<head><!-- site-head --><title>A</title><!-- /site-head --></head>";
const std::string kShellB = "<head><!-- site-head --><title>B</title><!-- /site-head --></head>";

Http::HttpResponse Respond(int status, const std::string& body, const std::string& etag) {
    Http::HttpResponse response;
    response.statusCode = status;
    response.body = body;
    if (!etag.empty()) {
        response.headers["etag"] = etag;  // any case: CloudFront's is lower case
    }
    return response;
}

// A clock the test moves by hand.
struct ManualClock {
    std::chrono::steady_clock::time_point now{std::chrono::seconds(1000)};
    PageShellSource::Clock Function() {
        return [this] { return now; };
    }
};

TEST(PageShellSourceTest, FetchesOnFirstUseAndThenAtMostOnceAMinute) {
    auto client = Http::Test::MakeTestHttpClient();
    ManualClock clock;
    PageShellSource source(client, kUrl, std::chrono::seconds(60), clock.Function());

    client->QueueResponse(Respond(200, kShellA, "\"a\""));
    std::optional<PageShell> first = source.Current();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->html, kShellA);
    EXPECT_EQ(first->etag, "\"a\"");
    ASSERT_EQ(client->GetRequestCount(), 1u);
    EXPECT_EQ(client->GetRequests()[0].url, kUrl);
    EXPECT_EQ(client->GetRequests()[0].method, "GET");
    EXPECT_GT(client->GetRequests()[0].timeoutMilliseconds, 0);
    EXPECT_EQ(client->GetRequests()[0].headers.count("If-None-Match"), 0u);

    // Within the minute: no request.
    clock.now += std::chrono::seconds(59);
    EXPECT_EQ(source.Current()->html, kShellA);
    EXPECT_EQ(client->GetRequestCount(), 1u);

    // After it: asked again, with the tag, and a 304 keeps the copy.
    clock.now += std::chrono::seconds(1);
    client->QueueResponse(Respond(304, "", ""));
    EXPECT_EQ(source.Current()->html, kShellA);
    ASSERT_EQ(client->GetRequestCount(), 2u);
    EXPECT_EQ(client->GetRequests()[1].headers.at("If-None-Match"), "\"a\"");
}

TEST(PageShellSourceTest, ANewTagReplacesTheCopy) {
    auto client = Http::Test::MakeTestHttpClient();
    ManualClock clock;
    PageShellSource source(client, kUrl, std::chrono::seconds(60), clock.Function());
    client->QueueResponse(Respond(200, kShellA, "\"a\""));
    source.Current();

    clock.now += std::chrono::seconds(61);
    client->QueueResponse(Respond(200, kShellB, "\"b\""));
    std::optional<PageShell> next = source.Current();
    EXPECT_EQ(next->html, kShellB);
    EXPECT_EQ(next->etag, "\"b\"");
}

TEST(PageShellSourceTest, AFailedFetchKeepsTheLastGoodCopy) {
    auto client = Http::Test::MakeTestHttpClient();
    ManualClock clock;
    PageShellSource source(client, kUrl, std::chrono::seconds(60), clock.Function());
    client->QueueResponse(Respond(200, kShellA, "\"a\""));
    source.Current();

    // An error...
    clock.now += std::chrono::seconds(61);
    client->QueueError("CloudFront is unreachable");
    EXPECT_EQ(source.Current()->html, kShellA);
    // ...a server error...
    clock.now += std::chrono::seconds(61);
    client->QueueResponse(Respond(503, "Service Unavailable", ""));
    EXPECT_EQ(source.Current()->html, kShellA);
    // ...and a file that isn't a template (an S3 error page, a bad build).
    clock.now += std::chrono::seconds(61);
    client->QueueResponse(Respond(200, "<html><head></head></html>", "\"x\""));
    EXPECT_EQ(source.Current()->html, kShellA);
    EXPECT_EQ(source.Current()->etag, "\"a\"");
    EXPECT_EQ(client->GetRequestCount(), 4u);
}

TEST(PageShellSourceTest, NothingUntilTheFirstFetchSucceeds) {
    auto client = Http::Test::MakeTestHttpClient();
    ManualClock clock;
    PageShellSource source(client, kUrl, std::chrono::seconds(60), clock.Function());

    client->QueueError("not yet");
    EXPECT_FALSE(source.Current().has_value());
    // A 304 with no copy to keep is no copy either.
    clock.now += std::chrono::seconds(61);
    client->QueueResponse(Respond(304, "", ""));
    EXPECT_FALSE(source.Current().has_value());

    clock.now += std::chrono::seconds(61);
    client->QueueResponse(Respond(200, kShellA, "\"a\""));
    EXPECT_EQ(source.Current()->html, kShellA);
}

TEST(PageShellSourceTest, TheEnvironmentNamesTheAddress) {
#ifdef _WIN32
    // _putenv_s with an empty value REMOVES the variable on Windows.
    _putenv_s(kPageShellUrlEnvironmentVariable, "");
#else
    unsetenv(kPageShellUrlEnvironmentVariable);
#endif
    EXPECT_EQ(MakePageShellSourceFromEnvironment(Http::Test::MakeTestHttpClient()), nullptr);

#ifdef _WIN32
    _putenv_s(kPageShellUrlEnvironmentVariable, kUrl);
#else
    setenv(kPageShellUrlEnvironmentVariable, kUrl, 1);
#endif
    PageShellSourcePtr source =
        MakePageShellSourceFromEnvironment(Http::Test::MakeTestHttpClient());
    ASSERT_NE(source, nullptr);
    EXPECT_EQ(source->Url(), kUrl);

#ifdef _WIN32
    _putenv_s(kPageShellUrlEnvironmentVariable, "");
#else
    unsetenv(kPageShellUrlEnvironmentVariable);
#endif
}

}  // namespace
}  // namespace Branding
