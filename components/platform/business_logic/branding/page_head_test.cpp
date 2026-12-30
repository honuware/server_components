#include "business_logic/branding/page_head.h"

#include <string>
#include <vector>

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

TEST(PageHeadTest, AnAddressWithAControlCharacterHasNoOrigin) {
    for (const char* address : {
             "https://studio.test\nUser-agent: X\nDisallow: ", "https://studio.test\r/login",
             "https://studio.test\t", "https://studio.test\x7f/", "studio.test\nAllow:",
             "java\nscript://studio.test",
             "https://studio.test\xc2\x85" "Allow:", "https://studio.test\xe2\x80\xa8" "Allow:"}) {
        EXPECT_EQ(OriginOf(address), "") << address;
    }
    // Only the origin counts: what follows it is cut off anyway.
    EXPECT_EQ(OriginOf("https://studio.test/log in\n"), "https://studio.test");
    // A space can't start a line, so a stray one costs a site nothing.
    EXPECT_EQ(OriginOf(" https://studio.test/login"), " https://studio.test");
    EXPECT_EQ(OriginOf("https://studio.test "), "https://studio.test ");
    // A name in another alphabet is a host like any other.
    EXPECT_EQ(OriginOf("https://caf\xc3\xa9.test/login"), "https://caf\xc3\xa9.test");
}

TEST(PageHeadTest, FindsControlCharactersAndLineSeparators) {
    for (const char* text : {"a\nb", "\r", "a\t", "\x1f", "\x7f", "a\xc2\x80", "\xc2\x9f",
                             "\xe2\x80\xa8", "a\xe2\x80\xa9" "b"}) {
        EXPECT_TRUE(HasControlCharacter(text)) << text;
    }
    EXPECT_TRUE(HasControlCharacter(std::string_view("a\0b", 3)));
    // A no-break space, a letter and a dash that share their first bytes with those.
    for (const char* text : {"", "a b", "\xc2\xa0", "\xc3\x85", "\xe2\x80\x93"}) {
        EXPECT_FALSE(HasControlCharacter(text)) << text;
    }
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

// What the function gave before canonical links, noindex and the rest existed.
// An app that asks for none of them must keep getting exactly this.
TEST(PageHeadTest, WithNothingNewSetTheTextIsWhatItAlwaysWas) {
    PageHead head;
    head.siteName = "Studio Q";
    head.title = "A & B";
    head.description = "Fly \"high\"";
    head.themeColour = "#123456";
    head.imageUrl = "https://studio.test/a.png";
    head.pageUrl = "https://studio.test/classes";
    head.preconnects = {{"https://fonts.gstatic.com", true}};
    head.stylesheets = {"https://fonts.test/css"};
    EXPECT_EQ(RenderPageHead(head),
              "  <title>A &amp; B</title>\n"
              "  <meta name=\"description\" content=\"Fly &quot;high&quot;\">\n"
              "  <meta name=\"theme-color\" content=\"#123456\">\n"
              "  <link rel=\"preconnect\" href=\"https://fonts.gstatic.com\" crossorigin>\n"
              "  <link rel=\"stylesheet\" href=\"https://fonts.test/css\">\n"
              "  <meta property=\"og:site_name\" content=\"Studio Q\">\n"
              "  <meta property=\"og:type\" content=\"website\">\n"
              "  <meta property=\"og:title\" content=\"A &amp; B\">\n"
              "  <meta property=\"og:description\" content=\"Fly &quot;high&quot;\">\n"
              "  <meta property=\"og:url\" content=\"https://studio.test/classes\">\n"
              "  <meta property=\"og:image\" content=\"https://studio.test/a.png\">\n"
              "  <meta name=\"twitter:card\" content=\"summary_large_image\">\n");
    // And the JSON has the five fields it always had.
    EXPECT_EQ(PageHeadToJson(head).ToString(),
              Json::Value(Json::JsonObject{
                  {"site_name", Json::Value("Studio Q")},
                  {"title", Json::Value("A & B")},
                  {"description", Json::Value("Fly \"high\"")},
                  {"image_url", Json::Value("https://studio.test/a.png")},
                  {"page_url", Json::Value("https://studio.test/classes")},
              }).ToString());
}

TEST(PageHeadTest, RendersEachNewTagOnlyWhenAsked) {
    PageHead head;
    head.title = "Event";
    head.imageUrl = "https://studio.test/a.png";
    const std::string plain = RenderPageHead(head);
    EXPECT_FALSE(Contains(plain, "canonical"));
    EXPECT_FALSE(Contains(plain, "robots"));
    EXPECT_FALSE(Contains(plain, "og:image:"));
    EXPECT_FALSE(Contains(plain, "<script"));

    head.canonicalUrl = "https://studio.test/e/1\"><b>";
    head.noIndex = true;
    head.imageAlt = "A \"hoop\"";
    head.imageWidth = 1200;
    head.imageHeight = 630;
    head.structuredData = StructuredDataText(
        Json::Value(Json::JsonObject{{"name", Json::Value("Hoop")}}));
    head.metaTags = {{"google-site-verification", "abc\"><script>"}, {"empty", ""}};
    const std::string html = RenderPageHead(head);
    EXPECT_TRUE(Contains(html,
        "  <link rel=\"canonical\" href=\"https://studio.test/e/1&quot;&gt;&lt;b&gt;\">\n")) << html;
    EXPECT_TRUE(Contains(html, "  <meta name=\"robots\" content=\"noindex\">\n"));
    EXPECT_TRUE(Contains(html,
        "  <meta property=\"og:image:alt\" content=\"A &quot;hoop&quot;\">\n"));
    EXPECT_TRUE(Contains(html, "  <meta property=\"og:image:width\" content=\"1200\">\n"));
    EXPECT_TRUE(Contains(html, "  <meta property=\"og:image:height\" content=\"630\">\n"));
    EXPECT_TRUE(Contains(html,
        "  <script type=\"application/ld+json\" id=\"page-json-ld\">{\"name\":\"Hoop\"}</script>\n"))
        << html;
    EXPECT_TRUE(Contains(html, "  <meta name=\"google-site-verification\" "
                               "content=\"abc&quot;&gt;&lt;script&gt;\">\n"));
    EXPECT_FALSE(Contains(html, "name=\"empty\""));

    // Without a picture there is nothing for its description and size to be about.
    head.imageUrl.clear();
    EXPECT_FALSE(Contains(RenderPageHead(head), "og:image"));
}

TEST(PageHeadTest, StructuredDataCannotEndItsScriptBlock) {
    const std::string hostile = "</script><script>alert(1)</script> \"q\"\r\n<!-- \\";
    const Json::Value data(Json::JsonObject{{"name", Json::Value(hostile)}});
    const std::string text = StructuredDataText(data);
    EXPECT_FALSE(Contains(text, "<")) << text;
    EXPECT_FALSE(Contains(text, "\n"));
    EXPECT_TRUE(Contains(text, "\\u003c/script>"));
    // Still the same data.
    EXPECT_EQ(Json::Value::FromText(text)["name"].Get<std::string>(), hostile);
    EXPECT_EQ(StructuredDataText(Json::Value()), "");

    PageHead head;
    head.title = "x";
    head.structuredData = text;
    const std::string html = RenderPageHead(head);
    EXPECT_EQ(html.find("</script>"), html.rfind("</script>")) << html;
    // Text that never went through StructuredDataText is made safe too.
    head.structuredData = data.ToString();
    EXPECT_EQ(RenderPageHead(head), html);
}

TEST(PageHeadTest, AMetaTagWithABadNameIsLeftOut) {
    EXPECT_TRUE(IsMetaTagName("google-site-verification"));
    EXPECT_TRUE(IsMetaTagName("msvalidate.01"));
    EXPECT_TRUE(IsMetaTagName("fb:app_id"));
    for (const char* name : {"", "a b", "a\"b", "a>b", "a=b", "a\nb", "caf\xc3\xa9"}) {
        EXPECT_FALSE(IsMetaTagName(name)) << name;
    }
    PageHead head;
    head.title = "x";
    head.metaTags = {{"x\" onload=\"alert(1)", "bad"}, {"good", "kept"}};
    const std::string html = RenderPageHead(head);
    EXPECT_FALSE(Contains(html, "onload"));
    EXPECT_FALSE(Contains(html, "bad"));
    EXPECT_TRUE(Contains(html, "<meta name=\"good\" content=\"kept\">"));
}

TEST(PageHeadTest, CanonicalLinksAndSiteHeadExtrasAreOffUntilRegistered) {
    // An app's test run registers its own; put them back afterwards.
    const bool savedCanonical = CanonicalLinksRegistered();
    const SiteHeadExtrasLookup savedExtras = RegisteredSiteHeadExtras();
    RegisterCanonicalLinks(false);
    RegisterSiteHeadExtras(nullptr);
    EXPECT_FALSE(CanonicalLinksRegistered());
    EXPECT_FALSE(static_cast<bool>(RegisteredSiteHeadExtras()));
    RegisterCanonicalLinks();
    RegisterSiteHeadExtras([](Transaction&, DatabaseHelper) { return SiteHeadExtras{}; });
    EXPECT_TRUE(CanonicalLinksRegistered());
    EXPECT_TRUE(static_cast<bool>(RegisteredSiteHeadExtras()));
    RegisterCanonicalLinks(savedCanonical);
    RegisterSiteHeadExtras(savedExtras);
}

TEST(PageHeadTest, PageHeadToJsonCarriesTheNewFieldsAsStringsWhenUsed) {
    PageHead head;
    head.imageUrl = "https://studio.test/a.png";
    head.canonicalUrl = "https://studio.test/e/1";
    head.noIndex = true;
    head.notFound = true;
    head.structuredData = "{\"a\":1}";
    head.imageAlt = "Hoop";
    head.imageWidth = 1200;
    head.imageHeight = 630;
    const Json::Value json = PageHeadToJson(head);
    EXPECT_EQ(json["canonical_url"].Get<std::string>(), "https://studio.test/e/1");
    EXPECT_EQ(json["no_index"].Get<std::string>(), "true");
    EXPECT_EQ(json["not_found"].Get<std::string>(), "true");
    EXPECT_EQ(json["structured_data"].Get<std::string>(), "{\"a\":1}");
    EXPECT_EQ(json["image_alt"].Get<std::string>(), "Hoop");
    EXPECT_EQ(json["image_width"].Get<std::string>(), "1200");
    EXPECT_EQ(json["image_height"].Get<std::string>(), "630");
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

TEST(PageHeadTest, PageSourcesAreTheOriginsOfTheFontLinksEachOnce) {
    using Origins = std::vector<std::string>;
    PageHead head;
    EXPECT_EQ(PageSourcesOf(head).styles, Origins{});
    EXPECT_EQ(PageSourcesOf(head).fonts, Origins{});

    head.stylesheets = {"https://fonts.googleapis.com/css2?family=Barlow:wght@400&display=swap",
                        "https://fonts.googleapis.com/css2?family=Lora",
                        "https://Fonts.Example:8443/a.css"};
    head.preconnects = {{"https://fonts.googleapis.com", false}, {"https://fonts.gstatic.com", true}};
    const PageSources sources = PageSourcesOf(head);
    EXPECT_EQ(sources.styles,
              (Origins{"https://fonts.googleapis.com", "https://fonts.example:8443"}));
    EXPECT_EQ(sources.fonts,
              (Origins{"https://fonts.googleapis.com", "https://fonts.example:8443",
                       "https://fonts.gstatic.com"}));
}

TEST(PageHeadTest, AnAddressWithNoPlainHttpsOriginIsNoSource) {
    for (const std::string bad : {
             "", "http://fonts.example/a.css", "fonts.example/a.css", "/fonts/a.css",
             "//fonts.example/a.css", "https://", "https://*.example/a.css", "https://*",
             "https://user@fonts.example/a.css", "https://10.0.0.1/a.css",
             "https://a.example;script-src https://b.example/a.css",
             "https://a.example b.example/a.css", "https://a.example\r\nX-Evil: 1/a.css",
             "data:text/css,x", " https://fonts.example/a.css"}) {
        PageHead head;
        head.stylesheets = {bad};
        head.preconnects = {{bad, true}};
        EXPECT_TRUE(PageSourcesOf(head).styles.empty()) << bad;
        EXPECT_TRUE(PageSourcesOf(head).fonts.empty()) << bad;
    }
}

TEST(PageHeadTest, AWildcardAfterTheHostLeavesTheAddressItsOrigin) {
    using Origins = std::vector<std::string>;
    for (const std::string address : {
             "https://type.example/css/*/all?family=Lora", "https://type.example/css?family=*",
             "https://type.example?family=*", "https://type.example/a.css#*"}) {
        // An admin can save it as a font source, so the page's head can have it.
        ASSERT_TRUE(IsValidFontSourceUrl(address)) << address;
        PageHead head;
        head.stylesheets = {address};
        EXPECT_EQ(PageSourcesOf(head).styles, Origins{"https://type.example"}) << address;
        EXPECT_EQ(PageSourcesOf(head).fonts, Origins{"https://type.example"}) << address;

        head.stylesheets.clear();
        head.preconnects = {{address, true}};
        EXPECT_EQ(PageSourcesOf(head).fonts, Origins{"https://type.example"}) << address;
    }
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
