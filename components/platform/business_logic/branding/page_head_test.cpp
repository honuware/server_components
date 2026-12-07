#include "business_logic/branding/page_head.h"

#include <string>

#include <gtest/gtest.h>

namespace Branding {
namespace {

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

TEST(PageHeadTest, EscapesTheFiveHtmlCharacters) {
    EXPECT_EQ(EscapeHtml("a & b < c > d \" e ' f"),
              "a &amp; b &lt; c &gt; d &quot; e &#39; f");
    EXPECT_EQ(EscapeHtml("plain"), "plain");
    EXPECT_EQ(EscapeHtml(""), "");
}

TEST(PageHeadTest, CountsCompleteBlocks) {
    EXPECT_EQ(CountSiteHeadBlocks("<head></head>"), 0u);
    EXPECT_EQ(CountSiteHeadBlocks("<!-- site-head --> x <!-- /site-head -->"), 1u);
    EXPECT_EQ(CountSiteHeadBlocks("<!-- site-head --> x"), 0u);
    EXPECT_EQ(CountSiteHeadBlocks(
                  "<!-- site-head --><!-- /site-head --><!-- site-head --><!-- /site-head -->"),
              2u);
}

TEST(PageHeadTest, FillsTheOneBlockAndKeepsItsMarkers) {
    const std::string shell =
        "<head>\n  <!-- site-head -->\n  <title>Old</title>\n  <!-- /site-head -->\n</head>";
    std::optional<std::string> filled = FillSiteHead(shell, "  <title>New</title>\n");
    ASSERT_TRUE(filled.has_value());
    EXPECT_EQ(*filled,
              "<head>\n  <!-- site-head -->\n  <title>New</title>\n  <!-- /site-head -->\n</head>");
    // And it can be filled again.
    EXPECT_EQ(CountSiteHeadBlocks(*filled), 1u);
}

TEST(PageHeadTest, RefusesAShellWithoutExactlyOneBlock) {
    EXPECT_FALSE(FillSiteHead("<head></head>", "x").has_value());
    EXPECT_FALSE(FillSiteHead("<!-- site-head --> no end", "x").has_value());
    EXPECT_FALSE(FillSiteHead("<!-- /site-head --> <!-- site-head -->", "x").has_value());
    EXPECT_FALSE(FillSiteHead(
        "<!-- site-head --><!-- /site-head --><!-- site-head --><!-- /site-head -->", "x")
        .has_value());
    EXPECT_FALSE(FillSiteHead("<!-- site-head --><!-- site-head --><!-- /site-head -->", "x")
        .has_value());
}

TEST(PageHeadTest, MakesAddressesAbsolute) {
    EXPECT_EQ(AbsoluteUrl("studio.test", "/classes"), "https://studio.test/classes");
    EXPECT_EQ(AbsoluteUrl("https://studio.test/", "/classes"), "https://studio.test/classes");
    EXPECT_EQ(AbsoluteUrl("http://localhost:4200", "img/a.png"), "http://localhost:4200/img/a.png");
    EXPECT_EQ(AbsoluteUrl("studio.test", "https://cdn.test/a.png"), "https://cdn.test/a.png");
    EXPECT_EQ(AbsoluteUrl("studio.test", ""), "");
    EXPECT_EQ(AbsoluteUrl("", "/classes"), "/classes");
}

TEST(PageHeadTest, AnAddressesOriginIsItsSchemeAndHost) {
    EXPECT_EQ(OriginOf("https://studio.test/login"), "https://studio.test");
    EXPECT_EQ(OriginOf("http://localhost:4200/login?next=/x"), "http://localhost:4200");
    EXPECT_EQ(OriginOf("https://studio.test"), "https://studio.test");
    EXPECT_EQ(OriginOf("studio.test/login"), "https://studio.test");
    EXPECT_EQ(OriginOf("https://studio.test#top"), "https://studio.test");
    EXPECT_EQ(OriginOf(""), "");
    EXPECT_EQ(OriginOf("https:///login"), "");
}

TEST(PageHeadTest, RendersEveryTagWithItsValueEscaped) {
    PageHead head;
    head.siteName = "Studio \"Q\"";
    head.title = "A & B";
    head.description = "<b>bold</b>";
    head.themeColour = "#123456";
    head.imageUrl = "https://studio.test/a.png?x=1&y=2";
    head.pageUrl = "https://studio.test/classes";
    head.preconnects = {{"https://fonts.gstatic.com", true}, {"https://fonts.googleapis.com", false}};
    head.stylesheets = {"https://fonts.googleapis.com/css2?family=Barlow&display=swap"};

    const std::string html = RenderPageHead(head);
    EXPECT_TRUE(Contains(html, "  <title>A &amp; B</title>\n"));
    EXPECT_TRUE(Contains(html, "<meta name=\"description\" content=\"&lt;b&gt;bold&lt;/b&gt;\">"));
    EXPECT_TRUE(Contains(html, "<meta name=\"theme-color\" content=\"#123456\">"));
    EXPECT_TRUE(Contains(html,
        "<link rel=\"preconnect\" href=\"https://fonts.gstatic.com\" crossorigin>"));
    EXPECT_TRUE(Contains(html, "<link rel=\"preconnect\" href=\"https://fonts.googleapis.com\">"));
    EXPECT_TRUE(Contains(html, "<link rel=\"stylesheet\" href=\""
        "https://fonts.googleapis.com/css2?family=Barlow&amp;display=swap\">"));
    EXPECT_TRUE(Contains(html, "<meta property=\"og:site_name\" content=\"Studio &quot;Q&quot;\">"));
    EXPECT_TRUE(Contains(html, "<meta property=\"og:title\" content=\"A &amp; B\">"));
    EXPECT_TRUE(Contains(html,
        "<meta property=\"og:image\" content=\"https://studio.test/a.png?x=1&amp;y=2\">"));
    EXPECT_TRUE(Contains(html, "<meta property=\"og:url\" content=\"https://studio.test/classes\">"));
    EXPECT_TRUE(Contains(html, "<meta name=\"twitter:card\" content=\"summary_large_image\">"));
    EXPECT_FALSE(Contains(html, "<b>"));
}

TEST(PageHeadTest, LeavesOutTagsWithNothingToSay) {
    PageHead head;
    head.title = "Only a title";
    const std::string html = RenderPageHead(head);
    EXPECT_TRUE(Contains(html, "<title>Only a title</title>"));
    EXPECT_FALSE(Contains(html, "name=\"description\""));
    EXPECT_FALSE(Contains(html, "theme-color"));
    EXPECT_FALSE(Contains(html, "og:image"));
    EXPECT_FALSE(Contains(html, "og:url"));
    EXPECT_FALSE(Contains(html, "<link"));
    EXPECT_TRUE(Contains(html, "<meta name=\"twitter:card\" content=\"summary\">"));
}

TEST(PageHeadTest, ThePageTagsLookupCanBeRegisteredAndCleared) {
    ClearPageTagsLookupForTest();
    EXPECT_FALSE(static_cast<bool>(RegisteredPageTagsLookup()));
    RegisterPageTagsLookup([](Transaction&, DatabaseHelper, std::string_view path)
                               -> std::optional<PageTags> {
        return PageTags{std::string(path), "", ""};
    });
    EXPECT_TRUE(static_cast<bool>(RegisteredPageTagsLookup()));
    ClearPageTagsLookupForTest();
    EXPECT_FALSE(static_cast<bool>(RegisteredPageTagsLookup()));
}

// Beta feedback 13.1: an app's fixed pages name the studio by token.
TEST(PageHeadTest, FillSiteNameReplacesEveryToken) {
    EXPECT_EQ(FillSiteName("Events at {site_name}.", "Studio Q"), "Events at Studio Q.");
    EXPECT_EQ(FillSiteName("{site_name} and {site_name}", "Q"), "Q and Q");
    EXPECT_EQ(FillSiteName("No token here", "Studio Q"), "No token here");
    EXPECT_EQ(FillSiteName("", "Studio Q"), "");
}

TEST(PageHeadTest, FillSiteNameSaysNothingWhenTheSiteHasNoName) {
    // "Events at ." would be worse than the site's own description.
    EXPECT_EQ(FillSiteName("Events at {site_name}.", ""), "");
    EXPECT_EQ(FillSiteName("Events", ""), "Events");
}

TEST(PageHeadTest, PageHeadToJsonCarriesThePagesFieldsAsStrings) {
    PageHead head;
    head.siteName = "Studio Q";
    head.title = "2026";
    head.description = "Fly with us.";
    head.imageUrl = "https://studio.test/a.jpg";
    head.pageUrl = "https://studio.test/classes/7";
    head.themeColour = "#123456";
    head.stylesheets.push_back("https://fonts.test/css");

    Json::Value json = PageHeadToJson(head);

    EXPECT_EQ(json["site_name"].Get<std::string>(), "Studio Q");
    // A title of digits stays a string.
    ASSERT_TRUE(json["title"].Is<std::string>());
    EXPECT_EQ(json["title"].Get<std::string>(), "2026");
    EXPECT_EQ(json["description"].Get<std::string>(), "Fly with us.");
    EXPECT_EQ(json["image_url"].Get<std::string>(), "https://studio.test/a.jpg");
    EXPECT_EQ(json["page_url"].Get<std::string>(), "https://studio.test/classes/7");
    // Fonts and colour come from site_info, not from here.
    EXPECT_FALSE(json.HasChild("theme_colour"));
    EXPECT_FALSE(json.HasChild("stylesheets"));
}

}  // namespace
}  // namespace Branding
