#include "business_logic/branding/site_index.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace Branding {
namespace {

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

TEST(SiteIndexTest, RobotsKeepsCrawlersOutOfThePrivatePathsAndNamesTheSitemap) {
    const std::string robots =
        RenderRobotsTxt({"/my/", "/manage"}, "https://studio.test/sitemap.xml");
    EXPECT_EQ(robots,
              "User-agent: *\n"
              "Disallow: /my/\n"
              "Disallow: /manage\n"
              "\n"
              "Sitemap: https://studio.test/sitemap.xml\n");
}

TEST(SiteIndexTest, RobotsWithNothingPrivateAllowsEverything) {
    const std::string robots = RenderRobotsTxt({}, "");
    EXPECT_EQ(robots, "User-agent: *\nAllow: /\n");
    EXPECT_FALSE(Contains(robots, "Sitemap"));
}

TEST(SiteIndexTest, SitemapListsEachPathOnceAsAnAbsoluteAddress) {
    const std::string sitemap = RenderSitemapXml(
        "https://studio.test", {"/", "/classes", "/classes/12", "/classes", "no-slash"});
    EXPECT_TRUE(Contains(sitemap, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"));
    EXPECT_TRUE(Contains(sitemap,
        "<urlset xmlns=\"http://www.sitemaps.org/schemas/sitemap/0.9\">"));
    EXPECT_TRUE(Contains(sitemap, "<url><loc>https://studio.test/</loc></url>"));
    EXPECT_TRUE(Contains(sitemap, "<url><loc>https://studio.test/classes</loc></url>"));
    EXPECT_TRUE(Contains(sitemap, "<url><loc>https://studio.test/classes/12</loc></url>"));
    EXPECT_FALSE(Contains(sitemap, "no-slash"));

    // Each once, in the order given.
    std::size_t count = 0;
    for (std::size_t at = sitemap.find("<loc>"); at != std::string::npos;
         at = sitemap.find("<loc>", at + 1)) {
        ++count;
    }
    EXPECT_EQ(count, 3u);
    EXPECT_LT(sitemap.find("/classes</loc>"), sitemap.find("/classes/12</loc>"));
    EXPECT_TRUE(Contains(sitemap, "</urlset>"));
}

TEST(SiteIndexTest, SitemapAddressesAreEscaped) {
    const std::string sitemap = RenderSitemapXml("https://studio.test", {"/a?x=1&y=<2>"});
    EXPECT_TRUE(Contains(sitemap, "<loc>https://studio.test/a?x=1&amp;y=&lt;2&gt;</loc>"))
        << sitemap;
}

TEST(SiteIndexTest, SitemapWithoutTheSitesAddressIsEmpty) {
    // A sitemap's addresses must be absolute; without an origin there are none.
    const std::string sitemap = RenderSitemapXml("", {"/", "/classes"});
    EXPECT_FALSE(Contains(sitemap, "<url>"));
    EXPECT_TRUE(Contains(sitemap, "</urlset>"));
}

TEST(SiteIndexTest, TheSourceCanBeRegisteredAndCleared) {
    // An app's test run registers its own; put it back afterwards.
    const SiteIndexSource saved = RegisteredSiteIndex();
    ClearSiteIndexForTest();
    EXPECT_FALSE(static_cast<bool>(RegisteredSiteIndex().pages));
    EXPECT_TRUE(RegisteredSiteIndex().privatePaths.empty());

    SiteIndexSource source;
    source.pages = [](Transaction&, DatabaseHelper) {
        return std::vector<std::string>{"/"};
    };
    source.privatePaths = {"/my/"};
    RegisterSiteIndex(source);
    EXPECT_TRUE(static_cast<bool>(RegisteredSiteIndex().pages));
    EXPECT_EQ(RegisteredSiteIndex().privatePaths, std::vector<std::string>{"/my/"});

    ClearSiteIndexForTest();
    EXPECT_FALSE(static_cast<bool>(RegisteredSiteIndex().pages));
    RegisterSiteIndex(saved);
}

}  // namespace
}  // namespace Branding
