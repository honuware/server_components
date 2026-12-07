#include "robots_and_sitemap.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/branding/site_index.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

crow::response Get(
    EndpointTestHelper& endpointHelper,
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers = {}) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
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

void SetSiteAddress(Transaction& transaction, TestDatabaseUtil& testDb) {
    Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
    secrets->AddSecret(transaction, Secrets::kMailSenderName, "Studio Q");
    // site_info's website_url is the sign-in page; the site is its origin.
    secrets->AddSecret(transaction, Secrets::kWebsiteAddressLogin, "https://studio.test/login");
}

// A site index for the duration of a test, putting back whatever was
// registered before (an app's test run registers its own).
class ScopedSiteIndex {
public:
    explicit ScopedSiteIndex(Branding::SiteIndexSource source)
        : saved_(Branding::RegisteredSiteIndex()) {
        Branding::RegisterSiteIndex(std::move(source));
    }
    ~ScopedSiteIndex() { Branding::RegisterSiteIndex(saved_); }

private:
    Branding::SiteIndexSource saved_;
};

Branding::SiteIndexSource StudioIndex() {
    Branding::SiteIndexSource source;
    source.pages = [](Transaction&, DatabaseHelper) {
        return std::vector<std::string>{"/", "/classes", "/classes/12"};
    };
    source.privatePaths = {"/my/", "/manage"};
    return source;
}

TEST(RobotsAndSitemapTest, RobotsNamesThePrivateAreasAndTheSitemap) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RobotsTxt", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        ScopedSiteIndex index(StudioIndex());

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200) << robots.body;
        EXPECT_EQ(robots.get_header_value("Content-Type"), "text/plain; charset=utf-8");
        EXPECT_EQ(robots.get_header_value("Cache-Control"), "public, max-age=3600");
        EXPECT_EQ(robots.get_header_value("Vary"), "X-Honuware-Site");
        EXPECT_EQ(robots.get_header_value("Set-Cookie"), "");
        EXPECT_EQ(robots.body,
                  "User-agent: *\n"
                  "Disallow: /my/\n"
                  "Disallow: /manage\n"
                  "\n"
                  "Sitemap: https://studio.test/sitemap.xml\n");
        // The page's data and photos stay open to crawlers.
        EXPECT_FALSE(Contains(robots.body, "/api"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(RobotsAndSitemapTest, SitemapListsTheAppsPagesOnTheSitesAddress) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SitemapXml", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        ScopedSiteIndex index(StudioIndex());

        crow::response sitemap = Get(endpointHelper, "/sitemap.xml");
        ASSERT_EQ(sitemap.code, 200) << sitemap.body;
        EXPECT_EQ(sitemap.get_header_value("Content-Type"), "application/xml; charset=utf-8");
        EXPECT_EQ(sitemap.get_header_value("Cache-Control"), "public, max-age=3600");
        EXPECT_TRUE(Contains(sitemap.body, "<loc>https://studio.test/</loc>")) << sitemap.body;
        EXPECT_TRUE(Contains(sitemap.body, "<loc>https://studio.test/classes</loc>"));
        EXPECT_TRUE(Contains(sitemap.body, "<loc>https://studio.test/classes/12</loc>"));
        EXPECT_FALSE(Contains(sitemap.body, "/login"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(RobotsAndSitemapTest, WithNothingRegisteredEverythingIsAllowedAndTheListIsEmpty) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SiteIndexEmpty", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        ScopedSiteIndex index(Branding::SiteIndexSource{});

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200);
        EXPECT_TRUE(Contains(robots.body, "User-agent: *\nAllow: /\n")) << robots.body;
        crow::response sitemap = Get(endpointHelper, "/sitemap.xml");
        ASSERT_EQ(sitemap.code, 200);
        EXPECT_FALSE(Contains(sitemap.body, "<url>"));
        EXPECT_TRUE(Contains(sitemap.body, "</urlset>"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(RobotsAndSitemapTest, WithoutTheSitesAddressThereIsNoSitemapToName) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SiteIndexNoAddress", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        secrets->AddSecret(transaction, Secrets::kWebsiteAddressLogin, "");
        ScopedSiteIndex index(StudioIndex());

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200);
        EXPECT_TRUE(Contains(robots.body, "Disallow: /my/"));
        EXPECT_FALSE(Contains(robots.body, "Sitemap:")) << robots.body;
        crow::response sitemap = Get(endpointHelper, "/sitemap.xml");
        EXPECT_FALSE(Contains(sitemap.body, "<url>")) << sitemap.body;
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
