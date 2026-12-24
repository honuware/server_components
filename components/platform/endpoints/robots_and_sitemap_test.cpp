#include "robots_and_sitemap.h"

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/branding/site_index.h"
#include "business_logic/branding/site_info_app_blocks.h"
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

// A block of site_info that can't be read, so the site's address can't either:
// both come from that one answer. Puts back the blocks an app registered.
class ScopedBrokenSiteInfo {
public:
    ScopedBrokenSiteInfo() : saved_(Branding::SiteInfoBlocks()) {
        Branding::RegisterSiteInfoBlock(
            "broken_for_test", [](Transaction&, DatabaseHelper) -> Json::Value {
                throw std::runtime_error("the database is away");
            });
    }
    ~ScopedBrokenSiteInfo() {
        Branding::ClearSiteInfoBlocksForTest();
        for (const Branding::SiteInfoBlock& block : saved_) {
            Branding::RegisterSiteInfoBlock(block.name, block.build);
        }
    }

private:
    std::vector<Branding::SiteInfoBlock> saved_;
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
        EXPECT_EQ(robots.get_header_value("Vary"), "X-Honuware-Site, Host");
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

TEST(RobotsAndSitemapTest, RobotsHasTheAppsRulesForSingleCrawlers) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RobotsCrawlerRules", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        Branding::SiteIndexSource source = StudioIndex();
        source.crawlerRules = [](Transaction& tx, DatabaseHelper) {
            // The rules may come from the database.
            const std::string agent =
                tx.RunSqlStatementReturningOneValue("SELECT 'GPT' || 'Bot'");
            return std::vector<Branding::CrawlerRule>{
                {agent, {"/"}}, {"SlowBot", {"/classes"}}, {"Bad\nAllow: /", {"/"}}};
        };
        ScopedSiteIndex index(source);

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200) << robots.body;
        EXPECT_EQ(robots.get_header_value("Cache-Control"), "public, max-age=3600");
        EXPECT_EQ(robots.body,
                  "User-agent: *\n"
                  "Disallow: /my/\n"
                  "Disallow: /manage\n"
                  "\n"
                  "User-agent: GPTBot\n"
                  "Disallow: /\n"
                  "\n"
                  "User-agent: SlowBot\n"
                  "Disallow: /classes\n"
                  "Disallow: /my/\n"
                  "Disallow: /manage\n"
                  "\n"
                  "Sitemap: https://studio.test/sitemap.xml\n");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(RobotsAndSitemapTest, WhenTheRulesCantBeReadThePrivatePathsStillStand) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RobotsRulesThrow", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        Branding::SiteIndexSource source = StudioIndex();
        source.crawlerRules = [](Transaction&, DatabaseHelper)
            -> std::vector<Branding::CrawlerRule> {
            throw std::runtime_error("the database is away");
        };
        ScopedSiteIndex index(source);

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200) << robots.body;
        EXPECT_EQ(robots.body,
                  "User-agent: *\n"
                  "Disallow: /my/\n"
                  "Disallow: /manage\n"
                  "\n"
                  "Sitemap: https://studio.test/sitemap.xml\n");
        // Not kept for an hour: the rules are back on the next request.
        EXPECT_EQ(robots.get_header_value("Cache-Control"), "no-store");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(RobotsAndSitemapTest, WhenTheSitesAddressCantBeReadThePrivatePathsStillStand) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RobotsAddressThrows", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        Branding::SiteIndexSource source = StudioIndex();
        source.crawlerRules = [](Transaction&, DatabaseHelper) {
            return std::vector<Branding::CrawlerRule>{{"ExampleBot", {"/"}}};
        };
        ScopedSiteIndex index(source);
        const std::string rules =
            "User-agent: *\n"
            "Disallow: /my/\n"
            "Disallow: /manage\n";

        {
            ScopedBrokenSiteInfo broken;
            crow::response robots = Get(endpointHelper, "/robots.txt");
            ASSERT_EQ(robots.code, 200) << robots.body;
            EXPECT_TRUE(robots.body.starts_with(rules)) << robots.body;
            EXPECT_TRUE(Contains(robots.body, "User-agent: ExampleBot\n")) << robots.body;
            EXPECT_FALSE(Contains(robots.body, "Sitemap:")) << robots.body;
            EXPECT_EQ(robots.get_header_value("Cache-Control"), "no-store");
        }

        // Whole again on the next request, and kept as it always was.
        crow::response robots = Get(endpointHelper, "/robots.txt");
        EXPECT_TRUE(Contains(robots.body, "Sitemap: https://studio.test/sitemap.xml\n"))
            << robots.body;
        EXPECT_NE(robots.get_header_value("Cache-Control"), "no-store");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(RobotsAndSitemapTest, PagesWithDatesAreUsedInsteadOfPages) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SitemapDates", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SetSiteAddress(transaction, testDb);
        Branding::SiteIndexSource source = StudioIndex();
        source.pagesWithDates = [](Transaction&, DatabaseHelper) {
            return std::vector<Branding::SitemapPage>{
                {"/events/1", 1798070400LL * 1000000}, {"/about", std::nullopt}};
        };
        ScopedSiteIndex index(source);

        crow::response sitemap = Get(endpointHelper, "/sitemap.xml");
        ASSERT_EQ(sitemap.code, 200) << sitemap.body;
        EXPECT_TRUE(Contains(sitemap.body, "<url><loc>https://studio.test/events/1</loc>"
                                           "<lastmod>2026-12-24</lastmod></url>")) << sitemap.body;
        EXPECT_TRUE(Contains(sitemap.body, "<url><loc>https://studio.test/about</loc></url>"));
        EXPECT_FALSE(Contains(sitemap.body, "/classes"));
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

TEST(RobotsAndSitemapTest, AHostileSiteAddressAddsNothing) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RobotsHostileAddress", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        secrets->AddSecret(transaction, Secrets::kWebsiteAddressLogin,
                           "https://studio.test\nUser-agent: X\nDisallow: ");
        ScopedSiteIndex index(StudioIndex());

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200) << robots.body;
        EXPECT_EQ(robots.body,
                  "User-agent: *\n"
                  "Disallow: /my/\n"
                  "Disallow: /manage\n");
        crow::response sitemap = Get(endpointHelper, "/sitemap.xml");
        ASSERT_EQ(sitemap.code, 200) << sitemap.body;
        EXPECT_FALSE(Contains(sitemap.body, "<url>")) << sitemap.body;
        EXPECT_FALSE(Contains(sitemap.body, "User-agent")) << sitemap.body;
    });
    Auth::ServerConfig::Shutdown();
}

// A space can't add a line, so a stray one takes nothing away.
TEST(RobotsAndSitemapTest, ASpaceInFrontOfTheSitesAddressLosesNothing) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RobotsSpacedAddress", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        secrets->AddSecret(transaction, Secrets::kWebsiteAddressLogin,
                           " https://studio.test/login");
        ScopedSiteIndex index(StudioIndex());

        crow::response robots = Get(endpointHelper, "/robots.txt");
        ASSERT_EQ(robots.code, 200) << robots.body;
        EXPECT_EQ(robots.body,
                  "User-agent: *\n"
                  "Disallow: /my/\n"
                  "Disallow: /manage\n"
                  "\n"
                  "Sitemap:  https://studio.test/sitemap.xml\n");
        crow::response sitemap = Get(endpointHelper, "/sitemap.xml");
        ASSERT_EQ(sitemap.code, 200) << sitemap.body;
        EXPECT_TRUE(Contains(sitemap.body, "<url><loc> https://studio.test/")) << sitemap.body;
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
