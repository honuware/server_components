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
#include "db_schema/site_fonts.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/table_helpers/site_fonts.h"
#include "db_schema/tenant_domains.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "util/http/http_client_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/secrets/site_settings_generation.h"
#include "util/web_origin.h"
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

// Canonical links and tags for every page, for the duration of a test, putting
// back whatever was registered before.
class ScopedSiteHead {
public:
    ScopedSiteHead(bool canonicalLinks, Branding::SiteHeadExtrasLookup extras)
        : savedCanonical_(Branding::CanonicalLinksRegistered()),
          savedExtras_(Branding::RegisteredSiteHeadExtras()) {
        Branding::RegisterCanonicalLinks(canonicalLinks);
        Branding::RegisterSiteHeadExtras(std::move(extras));
    }
    ~ScopedSiteHead() {
        Branding::RegisterCanonicalLinks(savedCanonical_);
        Branding::RegisterSiteHeadExtras(savedExtras_);
    }

private:
    bool savedCanonical_;
    Branding::SiteHeadExtrasLookup savedExtras_;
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
        EXPECT_EQ(page.get_header_value("Vary"), "X-Honuware-Site, Host");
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

// ---- the security policy a page is sent with in production mode ----

// The server in production mode, with the middleware that sends the policy on.
void StartProductionMode(Transaction& transaction, EndpointTestHelper& endpointHelper) {
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kServerProductionMode, "true");
    secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "studio.test");
    Auth::ServerConfig::Initialize(transaction, secrets, &endpointHelper.GetWebApp());
    endpointHelper.GetWebApp().GetApp().get_middleware<SecurityHeaders>().SetEnabled(true);
}

// Get(), with the middleware run after the route as Crow runs it on a real
// connection (handle_full doesn't).
crow::response GetWithPolicy(
    EndpointTestHelper& endpointHelper, const std::string& url, const std::string& ifNoneMatch = "") {
    auto& app = endpointHelper.GetWebApp().GetApp();
    WebApp::AppType::context_t middlewareContext{};
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = url;
    req.middleware_context = &middlewareContext;
    if (!ifNoneMatch.empty()) {
        req.add_header("If-None-Match", ifNoneMatch);
    }
    crow::response resp;
    app.handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    app.get_middleware<SecurityHeaders>().after_handle(
        req, resp, app.get_context<SecurityHeaders>(req));
    return resp;
}

// One directive's sources, each with a space on both sides: " 'self' https://a.test ".
std::string SourcesIn(const std::string& policy, const std::string& directive) {
    const std::size_t start = policy.find(directive + " ");
    if (start == std::string::npos) {
        return "";
    }
    const std::size_t from = start + directive.size();
    return policy.substr(from, policy.find(';', from) - from) + " ";
}

// Where a response's policy lets styles and fonts come from. Not the whole policy:
// the program these tests run in may have a component that adds to the rest of it.
std::string StylesAndFonts(crow::response& resp) {
    const std::string policy = resp.get_header_value("Content-Security-Policy");
    return "styles:" + SourcesIn(policy, "style-src") + "fonts:" + SourcesIn(policy, "font-src");
}

// StylesAndFonts for a response that allows no other site's.
constexpr const char* kOnlyOurOwn = "styles: 'self' 'unsafe-inline' fonts:";

// The addresses of the page's links of one kind, in the order they're in.
std::vector<std::string> LinksIn(const std::string& html, const std::string& rel) {
    const std::string start = "<link rel=\"" + rel + "\" href=\"";
    std::vector<std::string> links;
    for (std::size_t at = html.find(start); at != std::string::npos; at = html.find(start, at)) {
        at += start.size();
        links.push_back(html.substr(at, html.find('"', at) - at));
    }
    return links;
}

// A family from a font site of its own, in use.
void AddFontSite(
    Transaction& transaction, TestDatabaseUtil& testDb, const std::string& key,
    const std::string& baseUrl, const std::string& preconnects) {
    TableHelpers::SiteFonts fonts(testDb.GetDatabaseHelper());
    const int64_t source =
        fonts.AddSource(transaction, key, key, baseUrl, "display=swap", preconnects);
    fonts.AddFont(transaction, "Family " + key, "sans-serif",
                  DbSchema::kSiteFontSourceKindCdn, source, "family=" + key, 10);
    Secrets::NoteSiteSettingsChanged();
}

TEST(PageRouteTest, ThePolicyNamesEverySiteTheHeadLoadsAStylesheetFrom) {
    Auth::ServerConfig::Shutdown();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRoutePolicy", [&](Transaction& transaction) {
        ScopedPageTags noPageTags(nullptr);
        EndpointTestHelper endpointHelper(transaction, testDb);
        StartProductionMode(transaction, endpointHelper);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        AddFontSite(transaction, testDb, "google", "https://fonts.googleapis.com/css2",
                    "https://fonts.googleapis.com|false\nhttps://fonts.gstatic.com|true");
        AddFontSite(transaction, testDb, "other", "https://type.example:8443/css", "");

        crow::response page = GetWithPolicy(endpointHelper, "/account/profile");
        ASSERT_EQ(page.code, 200) << page.body;
        const std::string policy = page.get_header_value("Content-Security-Policy");
        EXPECT_EQ(SourcesIn(policy, "base-uri"), " 'self' ") << policy;
        const std::vector<std::string> stylesheets = LinksIn(page.body, "stylesheet");
        ASSERT_EQ(stylesheets.size(), 2u) << page.body;
        for (const std::string& stylesheet : stylesheets) {
            const std::string origin = " " + Util::NormalizeHttpsOrigin(stylesheet).origin + " ";
            EXPECT_TRUE(Contains(SourcesIn(policy, "style-src"), origin)) << stylesheet << policy;
            EXPECT_TRUE(Contains(SourcesIn(policy, "font-src"), origin)) << stylesheet << policy;
        }
        const std::vector<std::string> preconnects = LinksIn(page.body, "preconnect");
        ASSERT_EQ(preconnects.size(), 2u) << page.body;
        for (const std::string& preconnect : preconnects) {
            EXPECT_TRUE(Contains(SourcesIn(policy, "font-src"), " " + preconnect + " ")) << policy;
        }
        EXPECT_EQ(SourcesIn(policy, "script-src"), " 'self' ");
        EXPECT_EQ(SourcesIn(policy, "connect-src"), " 'self' ");
        EXPECT_EQ(SourcesIn(policy, "default-src"), " 'self' ");

        // The same from the cache, and with a 304.
        EXPECT_EQ(GetWithPolicy(endpointHelper, "/account/profile")
                      .get_header_value("Content-Security-Policy"), policy);
        crow::response unchanged =
            GetWithPolicy(endpointHelper, "/account/profile", page.get_header_value("ETag"));
        EXPECT_EQ(unchanged.code, 304);
        EXPECT_EQ(unchanged.get_header_value("Content-Security-Policy"), policy);

        // What isn't a page is allowed none of it.
        crow::response siteInfo = GetWithPolicy(endpointHelper, "/api/site_info");
        EXPECT_EQ(siteInfo.code, 200);
        EXPECT_EQ(StylesAndFonts(siteInfo), kOnlyOurOwn);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, AStudiosFontSiteIsInThePolicyOfItsNextPageAndNoOtherIs) {
    Auth::ServerConfig::Shutdown();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRoutePolicyOtherFonts", [&](Transaction& transaction) {
        // A page that names nothing (a 404) is a page too.
        ScopedPageTags tags([](Transaction&, DatabaseHelper, std::string_view path)
                                -> std::optional<Branding::PageTags> {
            Branding::PageTags pageTags;
            pageTags.notFound = path == "/missing";
            return pageTags;
        });
        EndpointTestHelper endpointHelper(transaction, testDb);
        StartProductionMode(transaction, endpointHelper);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());

        crow::response noFonts = GetWithPolicy(endpointHelper, "/");
        EXPECT_EQ(noFonts.code, 200);
        EXPECT_EQ(StylesAndFonts(noFonts), kOnlyOurOwn);

        AddFontSite(transaction, testDb, "studio", "https://type.example/css",
                    "https://type-files.example|true");
        const std::string expected =
            "styles: 'self' 'unsafe-inline' https://type.example "
            "fonts: 'self' https://type.example https://type-files.example ";
        crow::response page = GetWithPolicy(endpointHelper, "/");
        EXPECT_EQ(page.code, 200);
        EXPECT_EQ(StylesAndFonts(page), expected);
        crow::response missing = GetWithPolicy(endpointHelper, "/missing");
        EXPECT_EQ(missing.code, 404);
        EXPECT_EQ(StylesAndFonts(missing), expected);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, WhenTheFontsCantBeReadThePolicyIsSentWithoutThem) {
    Auth::ServerConfig::Shutdown();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRoutePolicyNoFonts", [&](Transaction& transaction) {
        ScopedPageTags noPageTags(nullptr);
        EndpointTestHelper endpointHelper(transaction, testDb);
        StartProductionMode(transaction, endpointHelper);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        // Undone with the rest of the test's transaction.
        transaction.RunSqlStatement("ALTER TABLE site_fonts RENAME TO site_fonts_gone");

        crow::response page = GetWithPolicy(endpointHelper, "/");
        EXPECT_EQ(page.code, 500);
        EXPECT_EQ(StylesAndFonts(page), kOnlyOurOwn);
        EXPECT_EQ(SourcesIn(page.get_header_value("Content-Security-Policy"), "base-uri"),
                  " 'self' ");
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

// The whole block, as the route gave it before an app could ask for more.
TEST(PageRouteTest, WithNothingNewRegisteredTheHeadIsWhatItAlwaysWas) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteUnchanged", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        ScopedSiteHead siteHead(false, nullptr);
        ScopedPageTags tags([](Transaction&, DatabaseHelper, std::string_view)
                                -> std::optional<Branding::PageTags> {
            return Branding::PageTags{"Aerial Flow", "Fly with us.", ""};
        });

        crow::response page = Get(endpointHelper, "/classes/7");
        ASSERT_EQ(page.code, 200);
        // The whole page: the shell, with this between its markers.
        const std::string shell = MakeShell("main-AAAA.js");
        const std::string start = "  <!-- site-head -->\n";
        const std::string end = "  <!-- /site-head -->\n";
        EXPECT_EQ(page.body,
            shell.substr(0, shell.find(start) + start.size()) +
            "  <title>Aerial Flow | Studio Q Yoga</title>\n"
            "  <meta name=\"description\" content=\"Fly with us.\">\n"
            "  <meta name=\"theme-color\" content=\"#123456\">\n"
            "  <meta property=\"og:site_name\" content=\"Studio Q\">\n"
            "  <meta property=\"og:type\" content=\"website\">\n"
            "  <meta property=\"og:title\" content=\"Aerial Flow | Studio Q Yoga\">\n"
            "  <meta property=\"og:description\" content=\"Fly with us.\">\n"
            "  <meta property=\"og:url\" content=\"https://studio.test/classes/7\">\n"
            "  <meta property=\"og:image\" content=\"https://studio.test/api/photo/logo.png\">\n"
            "  <meta name=\"twitter:card\" content=\"summary_large_image\">\n" +
            shell.substr(shell.find(end)));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, APageCanHaveACanonicalLinkStructuredDataAndTheSitesOwnTags) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteNewTags", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        ScopedSiteHead siteHead(true, [](Transaction& tx, DatabaseHelper) {
            Branding::SiteHeadExtras extras;
            extras.metaTags.emplace_back(
                "google-site-verification",
                tx.RunSqlStatementReturningOneValue("SELECT 'code' || '\"1'"));
            return extras;
        });
        ScopedPageTags tags([](Transaction&, DatabaseHelper, std::string_view path)
                                -> std::optional<Branding::PageTags> {
            if (path != "/events/1") {
                return std::nullopt;
            }
            Branding::PageTags pageTags;
            pageTags.title = "Hoop night";
            pageTags.imageUrl = "/api/photo/1.jpg";
            pageTags.imageAlt = "A hoop";
            pageTags.imageWidth = 1200;
            pageTags.imageHeight = 630;
            pageTags.structuredData = Json::Value(Json::JsonObject{
                {"name", Json::Value("</script><script>alert(1)</script>")}});
            return pageTags;
        });

        crow::response page = Get(endpointHelper, "/events/1?utm=x");
        ASSERT_EQ(page.code, 200);
        EXPECT_TRUE(Contains(page.body,
            "<link rel=\"canonical\" href=\"https://studio.test/events/1\">")) << page.body;
        EXPECT_TRUE(Contains(page.body,
            "<meta name=\"google-site-verification\" content=\"code&quot;1\">"));
        EXPECT_TRUE(Contains(page.body, "<meta property=\"og:image:alt\" content=\"A hoop\">"));
        EXPECT_TRUE(Contains(page.body, "<meta property=\"og:image:width\" content=\"1200\">"));
        EXPECT_TRUE(Contains(page.body, "<meta property=\"og:image:height\" content=\"630\">"));
        EXPECT_TRUE(Contains(page.body, "id=\"page-json-ld\">{\"name\":\"\\u003c/script>"));
        EXPECT_FALSE(Contains(page.body, "<script>alert"));

        // A page the app doesn't know has the site-wide ones and no more. An
        // address holding "://" is still a path on this site.
        crow::response other = Get(endpointHelper, "/x://evil.test/");
        EXPECT_TRUE(Contains(other.body,
            "<link rel=\"canonical\" href=\"https://studio.test/x://evil.test/\">")) << other.body;
        EXPECT_TRUE(Contains(other.body, "google-site-verification"));
        EXPECT_FALSE(Contains(other.body, "ld+json"));
        EXPECT_FALSE(Contains(other.body, "og:image:"));
        crow::response home = Get(endpointHelper, "/index.html");
        EXPECT_TRUE(Contains(home.body,
            "<link rel=\"canonical\" href=\"https://studio.test/\">"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, ANoIndexPageOrSiteStaysOutOfSearchAndHasNoCanonicalLink) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteNoIndex", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        ScopedPageTags tags([](Transaction&, DatabaseHelper, std::string_view path)
                                -> std::optional<Branding::PageTags> {
            Branding::PageTags pageTags;
            pageTags.title = "Past event";
            pageTags.noIndex = path == "/events/1";
            return pageTags;
        });
        const std::string noIndex = "<meta name=\"robots\" content=\"noindex\">";
        {
            ScopedSiteHead siteHead(true, nullptr);
            crow::response past = Get(endpointHelper, "/events/1");
            EXPECT_EQ(past.code, 200);
            EXPECT_TRUE(Contains(past.body, noIndex)) << past.body;
            EXPECT_FALSE(Contains(past.body, "canonical"));
            crow::response current = Get(endpointHelper, "/events/2");
            EXPECT_FALSE(Contains(current.body, noIndex));
            EXPECT_TRUE(Contains(current.body, "canonical"));
        }
        ScopedSiteHead siteHead(true, [](Transaction&, DatabaseHelper) {
            return Branding::SiteHeadExtras{{}, true};
        });
        crow::response anyPage = Get(endpointHelper, "/events/3");
        EXPECT_TRUE(Contains(anyPage.body, noIndex));
        EXPECT_FALSE(Contains(anyPage.body, "canonical"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, AnAddressThatNamesNothingIsA404WithThePageInIt) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRouteNotFound", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        ScopedSiteHead siteHead(true, nullptr);
        bool published = false;
        ScopedPageTags tags([&published](Transaction&, DatabaseHelper, std::string_view)
                                -> std::optional<Branding::PageTags> {
            Branding::PageTags pageTags;
            pageTags.title = published ? "Hoop night" : "Event not found";
            pageTags.notFound = !published;
            pageTags.suppressDefaults = !published;
            return pageTags;
        });

        crow::response missing = Get(endpointHelper, "/events/9", {{"If-None-Match", "*"}});
        EXPECT_EQ(missing.code, 404);
        EXPECT_EQ(missing.get_header_value("Cache-Control"), "no-store");
        EXPECT_EQ(missing.get_header_value("Vary"), "X-Honuware-Site, Host");
        EXPECT_EQ(missing.get_header_value("ETag"), "");
        EXPECT_EQ(missing.get_header_value("Content-Type"), "text/html; charset=utf-8");
        EXPECT_TRUE(Contains(missing.body, "<title>Event not found | Studio Q Yoga</title>"))
            << missing.body;
        EXPECT_TRUE(Contains(missing.body, "<app-root></app-root>"));
        EXPECT_TRUE(Contains(missing.body, "<meta name=\"robots\" content=\"noindex\">"));
        EXPECT_FALSE(Contains(missing.body, "canonical"));
        // suppressDefaults: neither the site's description nor its logo.
        EXPECT_FALSE(Contains(missing.body, "Classes for every body"));
        EXPECT_FALSE(Contains(missing.body, "og:image"));

        // Published a moment later: a page at once, not after the cache's minute.
        published = true;
        crow::response there = Get(endpointHelper, "/events/9");
        EXPECT_EQ(there.code, 200);
        EXPECT_TRUE(Contains(there.body, "<title>Hoop night | Studio Q Yoga</title>"));
        EXPECT_TRUE(Contains(there.body, "Classes for every body"));
        EXPECT_FALSE(there.get_header_value("ETag").empty());
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PageRouteTest, ThereIsNoCanonicalLinkWithoutTheSitesAddress) {
    const Json::Value noAddress = Json::Value::FromText("{\"display_name\":\"Studio Q\"}");
    EXPECT_EQ(BuildPageHead(noAddress, "/events", std::nullopt, {}, true).canonicalUrl, "");
    const Json::Value site = Json::Value::FromText(
        "{\"display_name\":\"Studio Q\",\"website_url\":\"https://studio.test/login\"}");
    EXPECT_EQ(BuildPageHead(site, "/events?a=b", std::nullopt, {}, true).canonicalUrl,
              "https://studio.test/events");
    EXPECT_EQ(BuildPageHead(site, "/events", std::nullopt).canonicalUrl, "");
}

TEST(PageRouteTest, AHostileSiteAddressIsInNoneOfThePagesTags) {
    const Json::Value site(Json::JsonObject{
        {"display_name", Json::Value("Studio Q")},
        {"website_url", Json::Value("https://studio.test\n\"><script>alert(1)</script>")},
        {"logo_url", Json::Value("/logo.png")},
    });
    const Branding::PageHead head = BuildPageHead(site, "/events", std::nullopt, {}, true);
    // As for a site with no address.
    EXPECT_EQ(head.canonicalUrl, "");
    EXPECT_EQ(head.pageUrl, "");
    EXPECT_EQ(head.imageUrl, "/logo.png");
    const std::string html = Branding::RenderPageHead(head);
    EXPECT_FALSE(Contains(html, "studio.test")) << html;
    EXPECT_FALSE(Contains(html, "script")) << html;
}

TEST(PageRouteTest, ASpaceInFrontOfTheSitesAddressLosesNoTags) {
    const Json::Value site = Json::Value::FromText(
        "{\"website_url\":\" https://studio.test/login\",\"logo_url\":\"/logo.png\"}");
    const Branding::PageHead head = BuildPageHead(site, "/events", std::nullopt);
    EXPECT_EQ(head.pageUrl, " https://studio.test/events");
    EXPECT_EQ(head.imageUrl, " https://studio.test/logo.png");
}

TEST(PageRouteTest, APicturesDescriptionIsNeverPutOnTheSitesLogo) {
    const Json::Value site = Json::Value::FromText(
        "{\"website_url\":\"https://studio.test\",\"logo_url\":\"/logo.png\"}");
    Branding::PageTags tags;
    tags.imageAlt = "A hoop";
    tags.imageWidth = 1200;
    const Branding::PageHead head = BuildPageHead(site, "/events/1", tags);
    EXPECT_EQ(head.imageUrl, "https://studio.test/logo.png");
    EXPECT_EQ(head.imageAlt, "");
    EXPECT_EQ(head.imageWidth, 0);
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

TEST(PageRouteTest, APageAtAnotherOfTheSitesAddressesIsSentToThePrimary) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageRoutePrimary", [&](Transaction& transaction) {
        ScopedPageTags noPageTags(nullptr);
        EndpointTestHelper endpointHelper(transaction, testDb);
        const auto sites =
            endpointHelper.InstallControlModeTenants(transaction, "site-alpha", "site-beta");
        CreateTenantDomainsTable(transaction);
        TableHelpers::TenantDomains domains(testDb.GetDatabaseHelper());
        const auto add = [&](int64_t tenantId, const std::string& domain, bool primary) {
            TableHelpers::TenantDomainRow row;
            row.tenantId = tenantId;
            row.domain = domain;
            row.isPrimary = primary;
            row.status = std::string(DbSchema::kDomainStatusActive);
            domains.Insert(transaction, row);
        };
        add(sites.a.tenantId, "www.alpha.example", true);
        add(sites.a.tenantId, "alpha.example", false);
        add(sites.b.tenantId, "beta.example", false);  // no primary
        ShellServer shellServer;
        endpointHelper.GetWebApp().SetPageShellSource(shellServer.MakeSource());
        const auto get = [&](const std::string& url, const std::string& rawUrl,
                             const std::string& host, const std::string& site = "by-host") {
            crow::request req;
            req.method = crow::HTTPMethod::Get;
            req.url = url;
            req.raw_url = rawUrl;
            req.add_header("X-Honuware-Site", site);
            req.add_header("Host", host);
            crow::response resp;
            endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
            ThreadPool::GetInstance().Shutdown();
            return resp;
        };

        crow::response moved = get("/classes/7", "/classes/7?day=mon&x=%2F", "Alpha.example:443");
        EXPECT_EQ(moved.code, 301);
        EXPECT_EQ(moved.get_header_value("Location"),
            "https://www.alpha.example/classes/7?day=mon&x=%2F");
        EXPECT_EQ(moved.get_header_value("Vary"), "X-Honuware-Site, Host");
        EXPECT_EQ(moved.get_header_value("Cache-Control"), "public, max-age=60");
        // Whatever the path holds, the host is the site's own.
        EXPECT_EQ(get("//evil.example", "//evil.example", "alpha.example")
            .get_header_value("Location"), "https://www.alpha.example//evil.example");
        EXPECT_EQ(get("/x", "http://evil.example/x", "alpha.example")
            .get_header_value("Location"), "https://www.alpha.example/");
        EXPECT_EQ(get("/x", "/x\r\nSet-Cookie: a=b", "alpha.example")
            .get_header_value("Location"), "https://www.alpha.example/");
        EXPECT_EQ(get("/x", "", "alpha.example")
            .get_header_value("Location"), "https://www.alpha.example/x");

        // Served where it is: the primary, a site with none, and one found by key.
        EXPECT_EQ(get("/classes", "/classes", "www.alpha.example").code, 200);
        EXPECT_EQ(get("/classes", "/classes", "beta.example").code, 200);
        EXPECT_EQ(get("/classes", "/classes", "alpha.example", "site-alpha").code, 200);

        // A payment processor's webhook to an old address still arrives.
        EXPECT_EQ(get("/api/site_info", "/api/site_info", "alpha.example").code, 200);
        EXPECT_EQ(get("/api/nothing", "/api/nothing", "alpha.example").code, 404);
        EXPECT_EQ(get("/robots.txt", "/robots.txt", "alpha.example").code, 200);
        EXPECT_EQ(get("/sitemap.xml", "/sitemap.xml", "alpha.example").code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
