#include "business_logic/branding/site_index.h"

#include <cstdint>
#include <optional>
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

TEST(SiteIndexTest, EachCrawlerRuleIsAGroupAfterTheOneForEveryone) {
    const std::string robots = RenderRobotsTxt(
        {"/my/", "/manage"}, "https://studio.test/sitemap.xml",
        {{"GPTBot", {"/"}}, {"SlowBot", {"/events", "/my/"}}});
    // A crawler with a group of its own reads only that one, so the private
    // paths are in SlowBot's too. "/" already covers them for GPTBot.
    EXPECT_EQ(robots,
              "User-agent: *\n"
              "Disallow: /my/\n"
              "Disallow: /manage\n"
              "\n"
              "User-agent: GPTBot\n"
              "Disallow: /\n"
              "\n"
              "User-agent: SlowBot\n"
              "Disallow: /events\n"
              "Disallow: /my/\n"
              "Disallow: /manage\n"
              "\n"
              "Sitemap: https://studio.test/sitemap.xml\n");
    // A rule with no paths and nothing private lets that crawler in.
    EXPECT_EQ(RenderRobotsTxt({}, "", {{"GoodBot", {}}}),
              "User-agent: *\nAllow: /\n\nUser-agent: GoodBot\nAllow: /\n");
}

TEST(SiteIndexTest, AHostileCrawlerRuleAddsNoLines) {
    const std::string plain = RenderRobotsTxt({"/my/"}, "");
    for (const char* agent : {"", "  ", "Bot\nAllow: /my/", "Bot\rAllow: /", "Bot\tx", "Bot\x7f",
                              "Bot\xc2\x85" "Allow: /", "Bot\xe2\x80\xa8" "Allow: /"}) {
        EXPECT_EQ(RenderRobotsTxt({"/my/"}, "", {{agent, {"/"}}}), plain) << agent;
    }
    // A bad path goes, the good one stays.
    EXPECT_EQ(RenderRobotsTxt({"/my/"}, "", {{"Bot", {"/x\nAllow: /", "", "/events"}}}),
              plain + "\nUser-agent: Bot\nDisallow: /events\nDisallow: /my/\n");
    // With only bad paths the whole rule goes, rather than letting the crawler in.
    EXPECT_EQ(RenderRobotsTxt({}, "", {{"Bot", {"/x\nAllow: /"}}}), RenderRobotsTxt({}, ""));
}

TEST(SiteIndexTest, AHostileSitemapAddressAddsNoLines) {
    const std::string plain = RenderRobotsTxt({"/my/"}, "", {{"Bot", {"/"}}});
    for (const char* address : {"https://studio.test\nUser-agent: X\nDisallow: /sitemap.xml",
                                "https://studio.test\rAllow: /", "\n", " ",
                                "https://studio.test\xe2\x80\xa9" "Allow: /"}) {
        EXPECT_EQ(RenderRobotsTxt({"/my/"}, address, {{"Bot", {"/"}}}), plain) << address;
    }
}

// What the function gave before dates existed: an app that gives none keeps it.
TEST(SiteIndexTest, SitemapWithoutDatesIsWhatItAlwaysWas) {
    EXPECT_EQ(RenderSitemapXml("https://studio.test", {"/", "/classes", "/"}),
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<urlset xmlns=\"http://www.sitemaps.org/schemas/sitemap/0.9\">\n"
              "  <url><loc>https://studio.test/</loc></url>\n"
              "  <url><loc>https://studio.test/classes</loc></url>\n"
              "</urlset>\n");
}

TEST(SiteIndexTest, SitemapDatesAreUtcDays) {
    constexpr int64_t kSecond = 1000000;
    const std::string sitemap = RenderDatedSitemapXml("https://studio.test", {
        {"/last-second", (1798070400 - 1) * kSecond},  // 2026-12-23T23:59:59Z
        {"/midnight", 1798070400 * kSecond},           // 2026-12-24T00:00:00Z
        {"/leap", 1709164800 * kSecond},               // 2024-02-29
        {"/undated", std::nullopt},
        {"/far", INT64_MAX},
        {"no-slash", 0},
        {"/midnight", 0},
        {"/a?x=1&y=2", 0},
    });
    EXPECT_TRUE(Contains(sitemap,
        "  <url><loc>https://studio.test/last-second</loc><lastmod>2026-12-23</lastmod></url>\n"))
        << sitemap;
    EXPECT_TRUE(Contains(sitemap, "/midnight</loc><lastmod>2026-12-24</lastmod>"));
    EXPECT_TRUE(Contains(sitemap, "/leap</loc><lastmod>2024-02-29</lastmod>"));
    EXPECT_TRUE(Contains(sitemap, "/undated</loc></url>"));
    // A date of five digits isn't one a sitemap can hold.
    EXPECT_TRUE(Contains(sitemap, "/far</loc></url>"));
    EXPECT_FALSE(Contains(sitemap, "no-slash"));
    EXPECT_EQ(sitemap.find("/midnight<"), sitemap.rfind("/midnight<"));
    EXPECT_TRUE(Contains(sitemap, "/a?x=1&amp;y=2</loc><lastmod>1970-01-01</lastmod>"));
    EXPECT_FALSE(Contains(RenderDatedSitemapXml("", {{"/", 0}}), "<url>"));
}

TEST(SiteIndexTest, ADatedSitemapIsCutAtTheMostItMayHold) {
    std::vector<SitemapPage> pages;
    for (std::size_t i = 0; i <= kMaxSitemapPages; ++i) {
        pages.push_back({"/p/" + std::to_string(i), std::nullopt});
    }
    const std::string cut = RenderDatedSitemapXml("https://studio.test", pages);
    EXPECT_TRUE(Contains(cut, "/p/49999</loc>"));
    EXPECT_FALSE(Contains(cut, "/p/50000</loc>"));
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
