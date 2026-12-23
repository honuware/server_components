#include "business_logic/branding/mail_layout.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "business_logic/branding/site_theme_tokens.h"
#include "test/src/util/counting_transaction.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Mail {
namespace {

// --- MailFontStack ---

TEST(MailLayoutTest, FontStackWithNoFamilyIsArial) {
    EXPECT_EQ(MailFontStack(""), "Arial, sans-serif");
}

TEST(MailLayoutTest, FontStackPutsTheStudiosFamilyBeforeArial) {
    EXPECT_EQ(MailFontStack("Barlow"), "Barlow, Arial, sans-serif");
}

TEST(MailLayoutTest, FontStackQuotesANameWithASpace) {
    EXPECT_EQ(MailFontStack("Open Sans"), "'Open Sans', Arial, sans-serif");
    // Already quoted: left as it is.
    EXPECT_EQ(MailFontStack("\"Din Bold\""), "\"Din Bold\", Arial, sans-serif");
}

TEST(MailLayoutTest, FontStackKeepsTheStudiosGenericFamilyLast) {
    EXPECT_EQ(MailFontStack("Lora, serif"), "Lora, Arial, serif");
}

TEST(MailLayoutTest, FontStackNamesArialOnce) {
    EXPECT_EQ(MailFontStack("Roboto, Arial, sans-serif"), "Roboto, Arial, sans-serif");
    EXPECT_EQ(MailFontStack("Arial"), "Arial, sans-serif");
    EXPECT_EQ(MailFontStack("Roboto, roboto"), "Roboto, Arial, sans-serif");
}

// --- MailLookFromTheme ---

TEST(MailLayoutTest, AnUnthemedStudioKeepsTheNeutralLook) {
    MailLook look = MailLookFromTheme({});
    MailLook neutral;
    EXPECT_EQ(look.fontFamily, "Arial, sans-serif");
    EXPECT_EQ(look.text, neutral.text);
    EXPECT_EQ(look.ink, neutral.ink);
    EXPECT_EQ(look.textMuted, neutral.textMuted);
    EXPECT_EQ(look.background, neutral.background);
    EXPECT_EQ(look.surface, neutral.surface);
    EXPECT_EQ(look.surfaceTint, neutral.surfaceTint);
    EXPECT_EQ(look.border, neutral.border);
    EXPECT_EQ(look.headerBackground, neutral.headerBackground);
    EXPECT_EQ(look.headerText, neutral.headerText);
    // The neutral look is the greys the templates always used.
    EXPECT_EQ(neutral.text, "#333333");
    EXPECT_EQ(neutral.headerBackground, "#4a5568");
}

TEST(MailLayoutTest, EachThemeRoleReachesItsPartOfTheLook) {
    KeyValueTable theme = {
        {"--font-body", "Barlow"},
        {"--theme-text", "#101010"},
        {"--theme-ink", "#202020"},
        {"--theme-text-muted", "#303030"},
        {"--theme-background", "#404040"},
        {"--theme-surface", "#505050"},
        {"--theme-surface-tint", "#606060"},
        {"--theme-border", "#707070"},
        {"--theme-inverse-surface", "#808080"},
        {"--theme-on-inverse-surface", "#909090"},
        // Not part of an email's look.
        {"--theme-primary", "#ff0000"},
    };
    MailLook look = MailLookFromTheme(theme);
    EXPECT_EQ(look.fontFamily, "Barlow, Arial, sans-serif");
    EXPECT_EQ(look.text, "#101010");
    EXPECT_EQ(look.ink, "#202020");
    EXPECT_EQ(look.textMuted, "#303030");
    EXPECT_EQ(look.background, "#404040");
    EXPECT_EQ(look.surface, "#505050");
    EXPECT_EQ(look.surfaceTint, "#606060");
    EXPECT_EQ(look.border, "#707070");
    EXPECT_EQ(look.headerBackground, "#808080");
    EXPECT_EQ(look.headerText, "#909090");
}

// --- LoadMailLook / LoadMailBranding: from the studio's Site Theme ---

TEST(MailLayoutTest, LoadsTheStudiosBodyFontAndColours) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest("site_theme_font_body", "Open Sans");
    secrets->AddSecretTest("site_theme_text", "#123456");
    secrets->AddSecretTest("site_theme_border", "#abcdef");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoadsTheStudiosBodyFontAndColours", [&](Transaction& transaction) {
        MailLook look = LoadMailLook(*secrets, transaction);
        EXPECT_EQ(look.fontFamily, "'Open Sans', Arial, sans-serif");
        EXPECT_EQ(look.text, "#123456");
        EXPECT_EQ(look.border, "#abcdef");
        // Not set: neutral.
        EXPECT_EQ(look.surfaceTint, MailLook().surfaceTint);
    });
}

// Beta feedback 9.2: the ten keys in one query, from the real rows.
TEST(MailLayoutTest, LoadsTheLookInOneQuery) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoadsTheLookInOneQuery", [&](Transaction& transaction) {
        Secrets::SecretsHelperPtr secrets =
            Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        secrets->AddSecret(transaction, "site_theme_font_body", "Barlow");
        secrets->AddSecret(transaction, "site_theme_border", "#abcdef");
        CountingTransaction counting(transaction);
        MailLook look = LoadMailLook(*secrets, counting);
        EXPECT_EQ(counting.GetStatementCount(), 1);
        EXPECT_EQ(look.fontFamily, "Barlow, Arial, sans-serif");
        EXPECT_EQ(look.border, "#abcdef");
        EXPECT_EQ(look.text, MailLook().text);
    });
}

// A hand-edited row that isn't a colour (or could close the CSS rule) never
// reaches the <style> block: Site Theme drops it, and the email stays neutral.
TEST(MailLayoutTest, IgnoresAThemeValueThatIsNotValid) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest("site_theme_text", "red; } body { display: none");
    secrets->AddSecretTest("site_theme_font_body", "Roboto} body{display:none");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("IgnoresAThemeValueThatIsNotValid", [&](Transaction& transaction) {
        MailLook look = LoadMailLook(*secrets, transaction);
        EXPECT_EQ(look.text, MailLook().text);
        EXPECT_EQ(look.fontFamily, "Arial, sans-serif");
    });
}

// LoadMailLook reads only the ten tokens an email uses, not the whole theme. It
// must still read the same keys, and judge the values the same way, as the
// Site Theme the website gets.
TEST(MailLayoutTest, ReadsTheSameValuesAsTheSiteTheme) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    const std::vector<std::pair<std::string, std::string>> rows = {
        {"site_theme_font_body", "Lora, serif"},
        {"site_theme_text", "#010101"},
        {"site_theme_ink", "#020202"},
        {"site_theme_text_muted", "#030303"},
        {"site_theme_background", "#040404"},
        {"site_theme_surface", "#050505"},
        {"site_theme_surface_tint", "#060606"},
        {"site_theme_border", "not a colour"},
        {"site_theme_inverse_surface", "#080808"},
        {"site_theme_on_inverse_surface", "#090909"},
    };
    for (const auto& [key, value] : rows) {
        secrets->AddSecretTest(key, value);
    }
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ReadsTheSameValuesAsTheSiteTheme", [&](Transaction& transaction) {
        MailLook look = LoadMailLook(*secrets, transaction);
        MailLook fromSiteTheme = MailLookFromTheme(Branding::LoadSiteTheme(*secrets, transaction));
        EXPECT_EQ(look.fontFamily, fromSiteTheme.fontFamily);
        EXPECT_EQ(look.text, fromSiteTheme.text);
        EXPECT_EQ(look.ink, fromSiteTheme.ink);
        EXPECT_EQ(look.textMuted, fromSiteTheme.textMuted);
        EXPECT_EQ(look.background, fromSiteTheme.background);
        EXPECT_EQ(look.surface, fromSiteTheme.surface);
        EXPECT_EQ(look.surfaceTint, fromSiteTheme.surfaceTint);
        EXPECT_EQ(look.border, fromSiteTheme.border);
        EXPECT_EQ(look.headerBackground, fromSiteTheme.headerBackground);
        EXPECT_EQ(look.headerText, fromSiteTheme.headerText);
        // And they are the studio's values, not the neutral ones.
        EXPECT_EQ(look.fontFamily, "Lora, Arial, serif");
        EXPECT_EQ(look.headerText, "#090909");
        EXPECT_EQ(look.border, MailLook().border);
    });
}

TEST(MailLayoutTest, LoadsTheStudiosNameAndLookTogether) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(Secrets::kMailSenderName, "Harbor Pilates");
    secrets->AddSecretTest("site_theme_font_body", "Lora");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoadsTheStudiosNameAndLookTogether", [&](Transaction& transaction) {
        MailBranding branding = LoadMailBranding(*secrets, transaction);
        TenantBranding plain = LoadTenantBranding(*secrets, transaction);
        EXPECT_EQ(branding.studioName, "Harbor Pilates");
        EXPECT_EQ(branding.senderName, plain.senderName);
        EXPECT_EQ(branding.senderAddress, plain.senderAddress);
        EXPECT_EQ(branding.websiteUrl, plain.websiteUrl);
        EXPECT_EQ(branding.look.fontFamily, "Lora, Arial, sans-serif");
    });
}

// --- MailBranding from a plain TenantBranding ---

TEST(MailLayoutTest, APlainBrandingHasTheNeutralLook) {
    TenantBranding plain;
    plain.studioName = "Harbor Pilates";
    plain.websiteUrl = "https://harbor.test/";
    MailBranding branding = plain;
    EXPECT_EQ(branding.studioName, "Harbor Pilates");
    EXPECT_EQ(branding.websiteUrl, "https://harbor.test/");
    EXPECT_EQ(branding.look.fontFamily, "Arial, sans-serif");
    EXPECT_EQ(branding.look.text, MailLook().text);
}

// --- MailBaseStyles / AddMailLookParams ---

TEST(MailLayoutTest, BaseStylesUseTheLook) {
    MailLook look;
    look.fontFamily = "Lora, Arial, sans-serif";
    look.text = "#111111";
    look.textMuted = "#222222";
    look.background = "#333334";
    look.headerBackground = "#444445";
    look.headerText = "#555556";
    std::string styles = MailBaseStyles(look);
    EXPECT_NE(styles.find("body { font-family: Lora, Arial, sans-serif;"), std::string::npos);
    EXPECT_NE(styles.find("color: #111111;"), std::string::npos);
    EXPECT_NE(styles.find(".header { background-color: #444445; color: #555556;"), std::string::npos);
    EXPECT_NE(styles.find(".content { padding: 20px; background-color: #333334; }"), std::string::npos);
    EXPECT_NE(styles.find(".footer { text-align: center; padding: 20px; color: #222222;"), std::string::npos);
    EXPECT_NE(styles.find(".muted { color: #222222; }"), std::string::npos);
    // Every placeholder was filled.
    EXPECT_EQ(styles.find("{"  "font_family}"), std::string::npos);
    EXPECT_EQ(styles.find("{text"), std::string::npos);
}

TEST(MailLayoutTest, AddsTheSharedStylesAndEveryColourToATemplatesParameters) {
    MailLook look;
    look.surfaceTint = "#0a0b0c";
    look.border = "#0d0e0f";
    KeyValueTable params;
    params["first_name"] = "Ada";
    AddMailLookParams(look, params);
    EXPECT_EQ(params["first_name"], "Ada");
    EXPECT_EQ(params["mail_base_styles"], MailBaseStyles(look));
    EXPECT_EQ(params["mail_surface_tint"], "#0a0b0c");
    EXPECT_EQ(params["mail_border"], "#0d0e0f");
    for (const char* key : {"mail_font_family", "mail_text", "mail_ink", "mail_text_muted",
                            "mail_background", "mail_surface", "mail_header_background",
                            "mail_header_text"}) {
        EXPECT_TRUE(params.count(key)) << key;
        EXPECT_FALSE(params[key].empty()) << key;
    }

    const std::string rendered = FormatString(
        "<style>\n{mail_base_styles}\n        .box { background-color: {mail_surface_tint}; }\n</style>",
        params);
    EXPECT_NE(rendered.find(".box { background-color: #0a0b0c; }"), std::string::npos);
    EXPECT_EQ(rendered.find("{mail_"), std::string::npos);
}

// --- FormatMailBody ---

TEST(MailLayoutTest, FormatMailBodyEscapesTheDataAndKeepsTheStyles) {
    MailLook look;
    look.fontFamily = MailFontStack("Open Sans");
    const std::string body = FormatMailBody(
        "<style>\n{mail_base_styles}\n.x { font-family: {mail_font_family}; }\n</style>\n"
        "<p>{first_name}</p>{footer}",
        { { "first_name", "<b>Ada</b>" }, { "footer", "<p>Bye</p>" } },
        look, { "footer" });
    EXPECT_EQ(body, NormalizeCrLf(
        "<style>\n" + MailBaseStyles(look) +
        "\n.x { font-family: 'Open Sans', Arial, sans-serif; }\n</style>\n"
        "<p>&lt;b&gt;Ada&lt;/b&gt;</p><p>Bye</p>"));
}

TEST(MailLayoutTest, FormatMailBodyEscapesAPieceNotNamedAsRaw) {
    EXPECT_EQ(FormatMailBody("{footer}\n", { { "footer", "<p>Bye</p>" } }, MailLook()),
              "&lt;p&gt;Bye&lt;/p&gt;\r\n");
}

}  // namespace
}  // namespace Mail
