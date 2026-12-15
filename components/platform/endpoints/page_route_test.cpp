#include "page_route.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/branding/page_head.h"
#include "business_logic/branding/page_shell_source.h"
#include "business_logic/tenancy/tenant_header.h"
#include "db_schema/people.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/http/http_client_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

constexpr const char* kShellUrl = "https://studio.test/shell/index.html";

// What the UI build ships, cut down: one marked block, a script after it.
std::string MakeShell(const std::string& script) {
    return "<!doctype html>\n<html lang=\"en\">\n<head>\n  <meta charset=\"utf-8\">\n"
           "  <!-- site-head -->\n  <title>Build default</title>\n  <!-- /site-head -->\n"
           "  <base href=\"/\">\n</head>\n<body>\n  <app-root></app-root>\n"
           "  <script src=\"" + script + "\" type=\"module\"></script>\n</body>\n</html>\n";
}

// A shell source over the test HTTP client that fetches on every request
// (refreshEvery 0), so a test can change what it serves between requests.
struct ShellServer {
    Http::Test::TestHttpClientPtr client = Http::Test::MakeTestHttpClient();
    std::string body = MakeShell("main-AAAA.js");
    bool failing = false;

    Branding::PageShellSourcePtr MakeSource() {
        client->SetResponseHandler([this](const Http::HttpRequest&) {
            if (failing) {
                throw std::runtime_error("CloudFront is unreachable");
            }
            Http::HttpResponse response;
            response.statusCode = 200;
            response.body = body;
            response.headers["ETag"] = "\"" + std::to_string(body.size()) + "\"";
            return response;
        });
        return std::make_shared<Branding::PageShellSource>(
            client, kShellUrl, std::chrono::seconds(0));
    }
};

crow::response Get(
    EndpointTestHelper& endpointHelper,
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers = {},
    crow::HTTPMethod method = crow::HTTPMethod::Get) {
    crow::request req;
    req.method = method;
    req.url = url;
    for (const auto& [name, value] : headers) {
        req.add_header(name, value);
    }
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

void SetStudio(Transaction& transaction, TestDatabaseUtil& testDb) {
    Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
    secrets->AddSecret(transaction, Secrets::kMailSenderName, "Studio Q");
    secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "studio.test");
    // What site_info reports as website_url: the sign-in page.
    secrets->AddSecret(transaction, Secrets::kWebsiteAddressLogin, "https://studio.test/login");
    secrets->AddSecret(transaction, Secrets::kSiteBrowserTitle, "Studio Q Yoga");
    secrets->AddSecret(transaction, Secrets::kSiteHeroSubline, "Classes for every body");
    secrets->AddSecret(transaction, Secrets::kSiteLogoUrl, "/api/photo/logo.png");
    secrets->AddSecret(transaction, "site_theme_primary", "#123456");
}

// A page tags lookup for the duration of a test, then whatever was there before. An app
// linked into this program registers its own at startup; a test of a site with no page
// tags sets nullptr, so it doesn't depend on an earlier test having cleared the app's.
class ScopedPageTags {
public:
    explicit ScopedPageTags(Branding::PageTagsLookup lookup)
        : saved_(Branding::RegisteredPageTagsLookup()) {
        Branding::RegisterPageTagsLookup(std::move(lookup));
    }
    ~ScopedPageTags() { Branding::RegisterPageTagsLookup(saved_); }

private:
    Branding::PageTagsLookup saved_;
};

TEST(PageRouteTest, PathsAreReadWithoutTheQueryAndTheRootObjectIsHome) {
    EXPECT_EQ(PagePathFromUrl("/classes/7?utm=x"), "/classes/7");
    EXPECT_EQ(PagePathFromUrl("/index.html"), "/");
    EXPECT_EQ(PagePathFromUrl("/"), "/");
    EXPECT_EQ(PagePathFromUrl(""), "/");
    EXPECT_TRUE(IsPagePath("/classes"));
    EXPECT_TRUE(IsPagePath("/apiary"));
    EXPECT_FALSE(IsPagePath("/api"));
    EXPECT_FALSE(IsPagePath("/api/site_info"));
}

TEST(PageRouteTest, ServesTheShellWithTheSitesOwnHead) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteSiteHead", [&](Transaction& transaction) {
        ScopedPageTags noPageTags(nullptr);
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        crow::response page = Get(endpointHelper, "/classes");
        ASSERT_EQ(page.code, 200) << page.body;
        EXPECT_EQ(page.get_header_value("Content-Type"), "text/html; charset=utf-8");
        EXPECT_TRUE(Contains(page.body, "<title>Studio Q Yoga</title>")) << page.body;
        EXPECT_TRUE(Contains(page.body,
            "<meta name=\"description\" content=\"Classes for every body\">"));
        EXPECT_TRUE(Contains(page.body, "<meta name=\"theme-color\" content=\"#123456\">"));
        EXPECT_TRUE(Contains(page.body,
            "<meta property=\"og:url\" content=\"https://studio.test/classes\">"));
        EXPECT_TRUE(Contains(page.body,
            "<meta property=\"og:image\" content=\"https://studio.test/api/photo/logo.png\">"));
        EXPECT_TRUE(Contains(page.body, "<meta property=\"og:site_name\" content=\"Studio Q\">"));
        // The build's defaults are replaced; the rest of the shell is untouched.
        EXPECT_FALSE(Contains(page.body, "Build default"));
        EXPECT_TRUE(Contains(page.body, "<script src=\"main-AAAA.js\" type=\"module\"></script>"));
        EXPECT_TRUE(Contains(page.body, "<!-- site-head -->"));

        // The cache header CloudFront keeps it by, and nothing personal on it.
        EXPECT_EQ(page.get_header_value("Cache-Control"),
                  "public, s-maxage=60, stale-if-error=86400");
        EXPECT_EQ(page.get_header_value("Vary"), "X-Honuware-Site");
        EXPECT_EQ(page.get_header_value("Set-Cookie"), "");

        // A matching tag is a 304.
        const std::string etag = page.get_header_value("ETag");
        ASSERT_FALSE(etag.empty());
        crow::response again = Get(endpointHelper, "/classes", {{"If-None-Match", etag}});
        EXPECT_EQ(again.code, 304);
        EXPECT_TRUE(again.body.empty());
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, AFontSavedOnSiteFontsIsOnTheNextPage) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteFonts", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        // An admin, signed in, as Manage ▸ Site Fonts is.
        DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
                           std::to_string(15LL * 60LL * 1000000LL));
        Auth::PersonHelper personHelper(databaseHelper);
        Auth::PersonInfo info{"page_font_admin@example.com", "Font", "Admin"};
        personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");
        std::string sessionToken;
        ASSERT_TRUE(personHelper.CreateSessionToken(transaction, secrets, info.email, sessionToken));
        int64_t personId = std::stoll(TableHelpers::People(databaseHelper)
            .LookupPersonByEmail(transaction, info.email).at(std::string(DbSchema::kPeopleId)));
        int64_t adminRoleId = TableHelpers::Roles(databaseHelper).AddRole(
            transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator");
        TableHelpers::RoleAssignments(databaseHelper)
            .AddRoleAssignment(transaction, personId, adminRoleId);
        Auth::CookieProperties properties;
        properties.path = "/";
        endpointHelper.GetCookieManagerTest()->SetCookie("session_token", sessionToken, properties);

        auto saveFamily = [&](const std::string& family) {
            crow::request req;
            req.method = crow::HTTPMethod::Put;
            req.url = "/api/manage/site_fonts";
            req.body = R"JSON({"sources": [{"source_key": "google", "display_name": "Google Fonts",
                "base_url": "https://fonts.googleapis.com/css2", "query_suffix": "display=swap",
                "preconnect_lines": "https://fonts.gstatic.com|true"}],
              "families": [{"family": ")JSON" + family + R"JSON(", "fallback": "sans-serif",
                "source_kind": "cdn", "source_key": "google", "spec": "family=)JSON" + family +
                R"JSON(:wght@400"}]})JSON";
            crow::response resp;
            endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
            ThreadPool::GetInstance().Shutdown();
            return resp.code;
        };

        ASSERT_EQ(saveFamily("Barlow"), 200);
        crow::response before = Get(endpointHelper, "/");
        ASSERT_EQ(before.code, 200);
        EXPECT_TRUE(Contains(before.body, "family=Barlow:wght@400")) << before.body;
        EXPECT_TRUE(Contains(before.body,
            "<link rel=\"preconnect\" href=\"https://fonts.gstatic.com\" crossorigin>"));

        ASSERT_EQ(saveFamily("Lora"), 200);
        crow::response after = Get(endpointHelper, "/");
        EXPECT_TRUE(Contains(after.body, "family=Lora:wght@400")) << after.body;
        EXPECT_FALSE(Contains(after.body, "family=Barlow"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, TheAppsPagesGetTheirOwnTagsAndOthersTheSites) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteTags", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        std::vector<std::string> asked;
        ScopedPageTags tags([&](Transaction&, DatabaseHelper, std::string_view path)
                                -> std::optional<Branding::PageTags> {
            asked.emplace_back(path);
            if (path == "/classes/7") {
                return Branding::PageTags{"Aerial Flow", "Fly with us.", "/api/photo/class7.jpg"};
            }
            if (path == "/") {
                return Branding::PageTags{"Home", "", ""};
            }
            return std::nullopt;
        });

        crow::response classPage = Get(endpointHelper, "/classes/7?from=share");
        ASSERT_EQ(classPage.code, 200);
        EXPECT_TRUE(Contains(classPage.body, "<title>Aerial Flow | Studio Q Yoga</title>"))
            << classPage.body;
        EXPECT_TRUE(Contains(classPage.body,
            "<meta name=\"description\" content=\"Fly with us.\">"));
        EXPECT_TRUE(Contains(classPage.body,
            "<meta property=\"og:image\" content=\"https://studio.test/api/photo/class7.jpg\">"));
        EXPECT_TRUE(Contains(classPage.body,
            "<meta name=\"twitter:card\" content=\"summary_large_image\">"));

        crow::response unknown = Get(endpointHelper, "/nowhere/at/all");
        ASSERT_EQ(unknown.code, 200);
        EXPECT_TRUE(Contains(unknown.body, "<title>Studio Q Yoga</title>"));
        EXPECT_TRUE(Contains(unknown.body,
            "<meta name=\"description\" content=\"Classes for every body\">"));

        // CloudFront asks for `/` as its default root object.
        crow::response home = Get(endpointHelper, "/index.html");
        ASSERT_EQ(home.code, 200);
        EXPECT_TRUE(Contains(home.body, "<title>Home | Studio Q Yoga</title>")) << home.body;
        EXPECT_EQ(asked, (std::vector<std::string>{"/classes/7", "/nowhere/at/all", "/"}));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, StudioDataIsEscaped) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteEscapes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        ScopedPageTags tags([](Transaction&, DatabaseHelper, std::string_view)
                                -> std::optional<Branding::PageTags> {
            return Branding::PageTags{"Pole & \"Hoop\" <script>alert(1)</script>",
                                      "It's <b>bold</b>", ""};
        });

        crow::response page = Get(endpointHelper, "/classes/1");
        ASSERT_EQ(page.code, 200);
        EXPECT_TRUE(Contains(page.body,
            "<title>Pole &amp; &quot;Hoop&quot; &lt;script&gt;alert(1)&lt;/script&gt; | "
            "Studio Q Yoga</title>")) << page.body;
        EXPECT_TRUE(Contains(page.body, "content=\"It&#39;s &lt;b&gt;bold&lt;/b&gt;\""));
        EXPECT_FALSE(Contains(page.body, "<script>alert"));
        EXPECT_FALSE(Contains(page.body, "<b>bold"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, ApiAddressesNeverReachThePageRoute) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteApi", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        crow::response unknownApi = Get(endpointHelper, "/api/no_such_endpoint");
        EXPECT_EQ(unknownApi.code, 404);
        EXPECT_FALSE(Contains(unknownApi.body, "<html"));
        crow::response bareApi = Get(endpointHelper, "/api");
        EXPECT_EQ(bareApi.code, 404);
        // A real endpoint still answers as itself.
        crow::response siteInfo = Get(endpointHelper, "/api/site_info");
        EXPECT_EQ(siteInfo.code, 200);
        EXPECT_FALSE(Contains(siteInfo.body, "<html"));
        // Only GET is a page: a POST to a page address keeps Crow's 404.
        crow::response post = Get(endpointHelper, "/classes", {}, crow::HTTPMethod::Post);
        EXPECT_EQ(post.code, 404);
        // None of these even asked for the shell.
        EXPECT_EQ(shellServer.client->GetRequestCount(), 0u);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, WithoutAShellThereIsNoPageRoute) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteNoShell", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        crow::response page = Get(endpointHelper, "/classes");
        EXPECT_EQ(page.code, 404);
        EXPECT_TRUE(page.body.empty());
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, Answers503UntilTheShellArrivesAndKeepsItAfter) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRoute503", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        ShellServer shellServer;
        shellServer.failing = true;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        crow::response starting = Get(endpointHelper, "/classes");
        EXPECT_EQ(starting.code, 503);
        EXPECT_EQ(starting.get_header_value("Cache-Control"), "no-store");

        shellServer.failing = false;
        crow::response up = Get(endpointHelper, "/classes");
        EXPECT_EQ(up.code, 200);

        // CloudFront goes away again: the last good copy carries on.
        shellServer.failing = true;
        crow::response kept = Get(endpointHelper, "/classes");
        EXPECT_EQ(kept.code, 200);
        EXPECT_EQ(kept.body, up.body);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, AUiDeployIsServedAtOnce) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteDeploy", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        crow::response before = Get(endpointHelper, "/about");
        EXPECT_TRUE(Contains(before.body, "main-AAAA.js"));

        // A new build's script names; the cached page must not outlive them.
        shellServer.body = MakeShell("main-BBBB.js");
        crow::response after = Get(endpointHelper, "/about");
        EXPECT_TRUE(Contains(after.body, "main-BBBB.js")) << after.body;
        EXPECT_FALSE(Contains(after.body, "main-AAAA.js"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, EachSiteGetsItsOwnHead) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteTwoSites", [&](Transaction& transaction) {
        ScopedPageTags noPageTags(nullptr);
        EndpointTestHelper endpointHelper(transaction, testDb);
        EndpointTestHelper::ControlTenants tenants =
            endpointHelper.InstallControlModeTenants(transaction, "page-site-a", "page-site-b");
        // A blank studio name makes each site's title its own name.
        endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kMailSenderName, "");
        endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kSiteBrowserTitle, "");
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        const std::string header(Tenancy::kSiteHeaderName);
        crow::response a = Get(endpointHelper, "/classes", {{header, "page-site-a"}});
        crow::response b = Get(endpointHelper, "/classes", {{header, "page-site-b"}});
        ASSERT_EQ(a.code, 200);
        ASSERT_EQ(b.code, 200);
        EXPECT_TRUE(Contains(a.body, "<title>" + tenants.a.displayName + "</title>")) << a.body;
        EXPECT_TRUE(Contains(b.body, "<title>" + tenants.b.displayName + "</title>")) << b.body;
        EXPECT_NE(a.get_header_value("ETag"), b.get_header_value("ETag"));
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
