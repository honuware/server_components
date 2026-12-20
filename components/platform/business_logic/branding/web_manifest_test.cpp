#include "business_logic/branding/web_manifest.h"

#include <string>

#include <gtest/gtest.h>

namespace Branding {
namespace {

Json::Value SiteInfo(
    const std::string& name,
    const std::string& logoUrl,
    const Json::JsonObject& theme) {
    return Json::Value(Json::JsonObject{
        {"display_name", Json::Value(name)},
        {"logo_url", Json::Value(logoUrl)},
        {"theme", Json::Value(theme)},
    });
}

std::string StringOf(const Json::Value& object, const std::string& key) {
    const Json::Value* value = nullptr;
    if (!object.HasChild(key, &value) || !value->Is<std::string>()) {
        return "<missing>";
    }
    return value->Get<std::string>();
}

TEST(WebManifestTest, ShortNameKeepsAShortNameWhole) {
    EXPECT_EQ(ManifestShortName("Studio Q"), "Studio Q");
    EXPECT_EQ(ManifestShortName("Twelve chars"), "Twelve chars");
    EXPECT_EQ(ManifestShortName("  Studio Q  "), "Studio Q");
}

TEST(WebManifestTest, ShortNameFallsBackToTheFirstWordThenTheFirstTwelveCharacters) {
    EXPECT_EQ(ManifestShortName("Sunrise Yoga and Wellness"), "Sunrise");
    EXPECT_EQ(ManifestShortName("Supercalifragilistic"), "Supercalifra");
    // 'é' is two bytes. 'a' and twelve of them is thirteen characters, so
    // the first twelve are kept, none cut in half.
    EXPECT_EQ(ManifestShortName("aéééééééééééé"), "aééééééééééé");
    EXPECT_EQ(ManifestShortName(""), "");
}

// The limit is twelve characters, not twelve bytes: a name with macrons is
// over twelve bytes well before it is over twelve characters.
TEST(WebManifestTest, ShortNameCountsCharactersNotBytes) {
    // 12 characters, 13 bytes.
    EXPECT_EQ(ManifestShortName("Ōhana Studio"), "Ōhana Studio");
    // 12 characters, 14 bytes.
    EXPECT_EQ(ManifestShortName("Pōhaku Ālana"), "Pōhaku Ālana");
    // 13 characters: now it is too long, and the first word is what is left.
    EXPECT_EQ(ManifestShortName("Ōhana Studios"), "Ōhana");
    // A first word of twelve characters (24 bytes) fits.
    EXPECT_EQ(ManifestShortName("éééééééééééé yoga"), "éééééééééééé");
}

TEST(WebManifestTest, HexColoursReadInBothLengthsAndNothingElse) {
    auto full = ParseHexColor("#E8743B");
    ASSERT_TRUE(full.has_value());
    EXPECT_EQ(full->red, 0xE8);
    EXPECT_EQ(full->green, 0x74);
    EXPECT_EQ(full->blue, 0x3B);

    auto shorthand = ParseHexColor("#f80");
    ASSERT_TRUE(shorthand.has_value());
    EXPECT_EQ(shorthand->red, 0xFF);
    EXPECT_EQ(shorthand->green, 0x88);
    EXPECT_EQ(shorthand->blue, 0x00);

    EXPECT_FALSE(ParseHexColor("").has_value());
    EXPECT_FALSE(ParseHexColor("e8743b").has_value());
    EXPECT_FALSE(ParseHexColor("#e8743").has_value());
    EXPECT_FALSE(ParseHexColor("#gggggg").has_value());
    EXPECT_FALSE(ParseHexColor("red").has_value());
}

TEST(WebManifestTest, OnlyThe192And512IconSizesAreOffered) {
    EXPECT_TRUE(IsManifestIconSize(192));
    EXPECT_TRUE(IsManifestIconSize(512));
    EXPECT_FALSE(IsManifestIconSize(0));
    EXPECT_FALSE(IsManifestIconSize(180));
    EXPECT_FALSE(IsManifestIconSize(100000));
}

TEST(WebManifestTest, TheManifestTakesTheNameAndTheThemesColours) {
    Json::Value info = SiteInfo("Studio Q Yoga", "", {
        {"--theme-inverse-surface", Json::Value("#112233")},
        {"--theme-primary", Json::Value("#aa0000")},
        {"--theme-background", Json::Value("#FAF7F2")},
    });
    WebManifestInput input = ManifestInputFromSiteInfo(info);
    EXPECT_EQ(input.name, "Studio Q Yoga");
    EXPECT_EQ(input.themeColor, "#112233");
    EXPECT_EQ(input.backgroundColor, "#faf7f2");
}

TEST(WebManifestTest, WithoutAHeaderColourTheBrandColourStandsIn) {
    Json::Value info = SiteInfo("Studio Q", "", {
        {"--theme-primary", Json::Value("#aa0000")},
    });
    WebManifestInput input = ManifestInputFromSiteInfo(info);
    EXPECT_EQ(input.themeColor, "#aa0000");
    EXPECT_EQ(input.backgroundColor, "");
}

TEST(WebManifestTest, ANothingValueInTheThemeIsLeftOutRatherThanCopied) {
    Json::Value info = SiteInfo("Studio Q", "", {
        {"--theme-inverse-surface", Json::Value("rgb(1,2,3)")},
        {"--theme-background", Json::Value("")},
    });
    WebManifestInput input = ManifestInputFromSiteInfo(info);
    EXPECT_EQ(input.themeColor, "");
    EXPECT_EQ(input.backgroundColor, "");
}

TEST(WebManifestTest, AnAnswerWithNoThemeAtAllStillGivesAName) {
    Json::Value info(Json::JsonObject{{"display_name", Json::Value("Studio Q")}});
    WebManifestInput input = ManifestInputFromSiteInfo(info);
    EXPECT_EQ(input.name, "Studio Q");
    EXPECT_EQ(input.themeColor, "");
    EXPECT_EQ(input.backgroundColor, "");
}

TEST(WebManifestTest, TheLogoIsASiteAssetOnlyWhenItPointsAtOne) {
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "/api/site_asset/logo.png", {})),
              "logo.png");
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "", {})), "");
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "https://cdn.test/logo.png", {})), "");
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "/api/photo/logo.png", {})), "");
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "/api/site_asset/", {})), "");
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "/api/site_asset/a/b.png", {})), "");
    EXPECT_EQ(LogoAssetNameFromSiteInfo(SiteInfo("S", "/api/site_asset/logo.png?x=1", {})), "");
}

TEST(WebManifestTest, OnlyPngAndJpegLogosCanBeMadeIntoIcons) {
    EXPECT_TRUE(CanMakeIconFromImageType("png"));
    EXPECT_TRUE(CanMakeIconFromImageType("jpeg"));
    EXPECT_FALSE(CanMakeIconFromImageType("svg"));
    EXPECT_FALSE(CanMakeIconFromImageType("gif"));
    EXPECT_FALSE(CanMakeIconFromImageType("webp"));
    EXPECT_FALSE(CanMakeIconFromImageType(""));
}

TEST(WebManifestTest, TheIconSitsOnThePageBackgroundOrWhite) {
    ImageResize::RgbColor themed = IconBackgroundFromSiteInfo(
        SiteInfo("S", "", {{"--theme-background", Json::Value("#102030")}}));
    EXPECT_EQ(themed.red, 0x10);
    EXPECT_EQ(themed.green, 0x20);
    EXPECT_EQ(themed.blue, 0x30);

    ImageResize::RgbColor plain = IconBackgroundFromSiteInfo(SiteInfo("S", "", {}));
    EXPECT_EQ(plain.red, 255);
    EXPECT_EQ(plain.green, 255);
    EXPECT_EQ(plain.blue, 255);
}

TEST(WebManifestTest, TheManifestCarriesTheFieldsABrowserChecksFor) {
    WebManifestInput input;
    input.name = "Studio Q Yoga";
    input.themeColor = "#112233";
    input.backgroundColor = "#faf7f2";
    input.hasIcons = true;

    Json::Value manifest = BuildWebManifest(input);
    EXPECT_EQ(StringOf(manifest, "name"), "Studio Q Yoga");
    EXPECT_EQ(StringOf(manifest, "short_name"), "Studio");
    EXPECT_EQ(StringOf(manifest, "start_url"), "/");
    EXPECT_EQ(StringOf(manifest, "display"), "standalone");
    EXPECT_EQ(StringOf(manifest, "theme_color"), "#112233");
    EXPECT_EQ(StringOf(manifest, "background_color"), "#faf7f2");

    const Json::Value* icons = nullptr;
    ASSERT_TRUE(manifest.HasChild("icons", &icons));
    ASSERT_EQ(icons->GetArray().size(), 2u);
    EXPECT_EQ(StringOf(icons->GetArray()[0], "src"), "/api/site_icon/192");
    EXPECT_EQ(StringOf(icons->GetArray()[0], "sizes"), "192x192");
    EXPECT_EQ(StringOf(icons->GetArray()[0], "type"), "image/png");
    EXPECT_EQ(StringOf(icons->GetArray()[1], "src"), "/api/site_icon/512");
    EXPECT_EQ(StringOf(icons->GetArray()[1], "sizes"), "512x512");
}

TEST(WebManifestTest, UnsetColoursAndMissingIconsAreLeftOutNotEmpty) {
    WebManifestInput input;
    input.name = "Studio Q";

    Json::Value manifest = BuildWebManifest(input);
    EXPECT_FALSE(manifest.HasChild("theme_color"));
    EXPECT_FALSE(manifest.HasChild("background_color"));
    const Json::Value* icons = nullptr;
    ASSERT_TRUE(manifest.HasChild("icons", &icons));
    EXPECT_TRUE(icons->GetArray().empty());
}

}  // namespace
}  // namespace Branding
