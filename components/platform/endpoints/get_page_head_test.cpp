#include "get_page_head.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/branding/page_head.h"
#include "business_logic/branding/page_shell_source.h"
#include "business_logic/tenancy/tenant_header.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "test/src/util/database_test_helper.h"
#include "util/http/http_client_test_util.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

crow::response AskPageHead(
    EndpointTestHelper& endpointHelper,
    const std::string& queryString,
    const std::vector<std::pair<std::string, std::string>>& headers = {}) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = "/api/page_head";
    req.url_params = crow::query_string(queryString);
    for (const auto& [name, value] : headers) {
        req.add_header(name, value);
    }
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

crow::response GetPage(EndpointTestHelper& endpointHelper, const std::string& url) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = url;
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
    secrets->AddSecret(transaction, Secrets::kWebsiteAddressLogin, "https://studio.test/login");
    secrets->AddSecret(transaction, Secrets::kSiteBrowserTitle, "Studio Q Yoga");
    secrets->AddSecret(transaction, Secrets::kSiteHeroSubline, "Classes for every body");
    secrets->AddSecret(transaction, Secrets::kSiteLogoUrl, "/api/photo/logo.png");
}

// A page tags lookup for the duration of a test, putting back whatever was
// registered before (an app's test run registers its own).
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

std::optional<Branding::PageTags> StudioPages(
    Transaction&, DatabaseHelper, std::string_view path) {
    if (path == "/classes/7") {
        return Branding::PageTags{"Aerial Flow", "Fly with us.", "/api/photo/class7.jpg"};
    }
    if (path == "/events") {
        return Branding::PageTags{"Events", "Workshops coming up at {site_name}.", ""};
    }
    return std::nullopt;
}

TEST(GetPageHeadTest, AnswersThePagesOwnTags) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadOwnTags", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ScopedPageTags tags(&StudioPages);

        crow::response resp = AskPageHead(endpointHelper, "?path=%2Fclasses%2F7");
        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "application/json");
        const Json::Value head = Json::Value::FromText(resp.body);
        EXPECT_EQ(head["title"].Get<std::string>(), "Aerial Flow | Studio Q Yoga");
        EXPECT_EQ(head["description"].Get<std::string>(), "Fly with us.");
        EXPECT_EQ(head["image_url"].Get<std::string>(), "https://studio.test/api/photo/class7.jpg");
        EXPECT_EQ(head["page_url"].Get<std::string>(), "https://studio.test/classes/7");
        EXPECT_EQ(head["site_name"].Get<std::string>(), "Studio Q");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPageHeadTest, AFixedPageNamesTheStudioAndAnUnknownOneGetsTheSites) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadFixedPage", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ScopedPageTags tags(&StudioPages);

        const Json::Value events =
            Json::Value::FromText(AskPageHead(endpointHelper, "?path=/events").body);
        EXPECT_EQ(events["title"].Get<std::string>(), "Events | Studio Q Yoga");
        EXPECT_EQ(events["description"].Get<std::string>(), "Workshops coming up at Studio Q.");

        // The query string and the root object are read as the page route reads them.
        const Json::Value home =
            Json::Value::FromText(AskPageHead(endpointHelper, "?path=/index.html").body);
        EXPECT_EQ(home["title"].Get<std::string>(), "Studio Q Yoga");
        EXPECT_EQ(home["description"].Get<std::string>(), "Classes for every body");
        EXPECT_EQ(home["image_url"].Get<std::string>(), "https://studio.test/api/photo/logo.png");
        EXPECT_EQ(home["page_url"].Get<std::string>(), "https://studio.test/");

        const Json::Value unknown = Json::Value::FromText(
            AskPageHead(endpointHelper, "?path=%2Fnowhere%3Futm%3Dx").body);
        EXPECT_EQ(unknown["title"].Get<std::string>(), "Studio Q Yoga");
        EXPECT_EQ(unknown["page_url"].Get<std::string>(), "https://studio.test/nowhere");
    });
    Auth::ServerConfig::Shutdown();
}

// The served page and the answer come from the same code, so they agree.
TEST(GetPageHeadTest, SaysWhatTheServedPageSays) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadMatchesPage", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ScopedPageTags tags(&StudioPages);
        auto client = Http::Test::MakeTestHttpClient();
        client->SetResponseHandler([](const Http::HttpRequest&) {
            Http::HttpResponse response;
            response.statusCode = 200;
            response.body = "<html><head><!-- site-head --><!-- /site-head --></head></html>";
            response.headers["ETag"] = "\"shell-1\"";
            return response;
        });
        endpointHelper.GetWebApp().SetPageShellSource(std::make_shared<Branding::PageShellSource>(
            client, "https://studio.test/shell/index.html", std::chrono::seconds(0)));

        for (const std::string path : {"/classes/7", "/events", "/about"}) {
            const Json::Value head =
                Json::Value::FromText(AskPageHead(endpointHelper, "?path=" + path).body);
            const std::string page = GetPage(endpointHelper, path).body;
            EXPECT_TRUE(Contains(page,
                "<title>" + Branding::EscapeHtml(head["title"].Get<std::string>()) + "</title>"))
                << path << "\n" << page;
            EXPECT_TRUE(Contains(page, "<meta name=\"description\" content=\"" +
                Branding::EscapeHtml(head["description"].Get<std::string>()) + "\">")) << path;
            EXPECT_TRUE(Contains(page, "<meta property=\"og:url\" content=\"" +
                head["page_url"].Get<std::string>() + "\">")) << path;
        }
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPageHeadTest, CarriesWhatThePageAsksForAndNothingElse) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadNewFields", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);
        ScopedPageTags tags([](Transaction&, DatabaseHelper, std::string_view path)
                                -> std::optional<Branding::PageTags> {
            Branding::PageTags pageTags;
            if (path == "/events/1") {
                pageTags.imageUrl = "/api/photo/1.jpg";
                pageTags.imageAlt = "A hoop";
                pageTags.imageWidth = 1200;
                pageTags.imageHeight = 630;
                pageTags.structuredData = Json::Value(
                    Json::JsonObject{{"name", Json::Value("<b>")}});
            } else if (path == "/events/9") {
                pageTags.notFound = true;
            }
            return pageTags;
        });
        const bool savedCanonical = Branding::CanonicalLinksRegistered();

        Branding::RegisterCanonicalLinks(false);
        Json::Value plain =
            Json::Value::FromText(AskPageHead(endpointHelper, "?path=/classes").body);
        for (const char* field : {"canonical_url", "no_index", "not_found", "structured_data",
                                  "image_alt", "image_width", "image_height"}) {
            EXPECT_FALSE(plain.HasChild(field)) << field;
        }

        Branding::RegisterCanonicalLinks(true);
        Json::Value event =
            Json::Value::FromText(AskPageHead(endpointHelper, "?path=/events/1").body);
        const crow::response missingResp = AskPageHead(endpointHelper, "?path=/events/9");
        Branding::RegisterCanonicalLinks(savedCanonical);

        EXPECT_EQ(event["canonical_url"].Get<std::string>(), "https://studio.test/events/1");
        EXPECT_EQ(event["structured_data"].Get<std::string>(), "{\"name\":\"\\u003cb>\"}");
        EXPECT_EQ(event["image_alt"].Get<std::string>(), "A hoop");
        ASSERT_TRUE(event["image_width"].Is<std::string>());
        EXPECT_EQ(event["image_width"].Get<std::string>(), "1200");
        EXPECT_EQ(event["image_height"].Get<std::string>(), "630");
        EXPECT_FALSE(event.HasChild("no_index"));

        // The head was found, even though the page wasn't.
        EXPECT_EQ(missingResp.code, 200);
        Json::Value missing = Json::Value::FromText(missingResp.body);
        EXPECT_EQ(missing["not_found"].Get<std::string>(), "true");
        EXPECT_EQ(missing["no_index"].Get<std::string>(), "true");
        EXPECT_FALSE(missing.HasChild("canonical_url"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPageHeadTest, IsPublicReadsNoSessionAndRevalidates) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadCaching", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetStudio(transaction, testDb);

        crow::response first = AskPageHead(endpointHelper, "?path=/classes");
        ASSERT_EQ(first.code, 200);
        EXPECT_EQ(first.get_header_value("Cache-Control"), "no-cache");
        EXPECT_EQ(first.get_header_value("Vary"), "X-Honuware-Site, Host");
        EXPECT_EQ(first.get_header_value("Set-Cookie"), "");
        const std::string etag = first.get_header_value("ETag");
        ASSERT_FALSE(etag.empty());

        crow::response again =
            AskPageHead(endpointHelper, "?path=/classes", {{"If-None-Match", etag}});
        EXPECT_EQ(again.code, 304);
        EXPECT_TRUE(again.body.empty());
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPageHeadTest, RefusesWhatIsntAPageAddress) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadRefuses", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        EXPECT_EQ(AskPageHead(endpointHelper, "").code, 400);
        EXPECT_EQ(AskPageHead(endpointHelper, "?path=").code, 400);
        EXPECT_EQ(AskPageHead(endpointHelper, "?path=classes").code, 400);
        EXPECT_EQ(AskPageHead(endpointHelper, "?path=https%3A%2F%2Fevil.test%2F").code, 400);
        EXPECT_EQ(AskPageHead(endpointHelper, "?path=/api/site_info").code, 400);
        EXPECT_EQ(AskPageHead(endpointHelper, "?path=/" + std::string(1100, 'a')).code, 400);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPageHeadTest, EachSiteGetsItsOwnTitle) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PageHeadTwoSites", [&](Transaction& transaction) {
        ScopedPageTags noPageTags(nullptr);
        EndpointTestHelper endpointHelper(transaction, testDb);
        EndpointTestHelper::ControlTenants tenants =
            endpointHelper.InstallControlModeTenants(transaction, "head-site-a", "head-site-b");
        endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kMailSenderName, "");
        endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kSiteBrowserTitle, "");

        const std::string header(Tenancy::kSiteHeaderName);
        const Json::Value a = Json::Value::FromText(
            AskPageHead(endpointHelper, "?path=/classes", {{header, "head-site-a"}}).body);
        const Json::Value b = Json::Value::FromText(
            AskPageHead(endpointHelper, "?path=/classes", {{header, "head-site-b"}}).body);
        EXPECT_EQ(a["title"].Get<std::string>(), tenants.a.displayName);
        EXPECT_EQ(b["title"].Get<std::string>(), tenants.b.displayName);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
