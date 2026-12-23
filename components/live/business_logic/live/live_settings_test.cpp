#include "business_logic/live/live_settings.h"

#include <string>

#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Live {
namespace {

TEST(LiveSettingsTest, DefaultsWithNothingSet) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSettingsDefaults", [&](Transaction& transaction) {
        const LiveSettings settings(transaction, Secrets::Test::MakeTestSecretsHelper());
        EXPECT_EQ(settings.StageLimit(), 2);
        EXPECT_EQ(settings.ConsentText(), kDefaultConsentText);
        EXPECT_EQ(settings.ConsentVersion().size(), 16u);
        EXPECT_TRUE(settings.AsksGuestsToConfirmAdult());
        EXPECT_EQ(settings.StunUrl(), kDefaultStunUrl);
        EXPECT_EQ(settings.RelayUrl(), "");
        EXPECT_EQ(settings.RelaySharedSecret(), "");
        EXPECT_EQ(settings.RelayCredentialSeconds(), 6 * 60 * 60);
    });
}

TEST(LiveSettingsTest, NumbersStayInsideTheirLimits) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSettingsNumbers", [&](Transaction& transaction) {
        const auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const LiveSettings settings(transaction, secrets);
        const auto limit = [&](std::string_view value) {
            secrets->AddSecretTest(kStageLimitSetting, value);
            return settings.StageLimit();
        };
        EXPECT_EQ(limit("3"), 3);
        EXPECT_EQ(limit("4"), 4);
        EXPECT_EQ(limit("5"), 4);
        EXPECT_EQ(limit("0"), 1);
        EXPECT_EQ(limit("-1"), 1);
        EXPECT_EQ(limit("lots"), 2);
        EXPECT_EQ(limit("99999999999999999999999"), 2);
        const auto seconds = [&](std::string_view value) {
            secrets->AddSecretTest(kRelayCredentialSecondsSetting, value);
            return settings.RelayCredentialSeconds();
        };
        EXPECT_EQ(seconds("3600"), 3600);
        EXPECT_EQ(seconds("1"), 600);
        EXPECT_EQ(seconds("999999"), 86400);
    });
}

TEST(LiveSettingsTest, AnotherWordingIsAnotherVersion) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSettingsConsent", [&](Transaction& transaction) {
        const auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const LiveSettings settings(transaction, secrets);
        const std::string first = settings.ConsentVersion();
        secrets->AddSecretTest(kConsentTextSetting, "You will be on camera.");
        EXPECT_EQ(settings.ConsentText(), "You will be on camera.");
        EXPECT_NE(settings.ConsentVersion(), first);
        secrets->AddSecretTest(kConsentTextSetting, "  ");
        EXPECT_EQ(settings.ConsentVersion(), first);
    });
}

TEST(LiveSettingsTest, SwitchesAndAddresses) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSettingsAddresses", [&](Transaction& transaction) {
        const auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const LiveSettings settings(transaction, secrets);
        for (const char* off : { "false", "Off", "NO", "0" }) {
            secrets->AddSecretTest(kConfirmAdultSetting, off);
            EXPECT_FALSE(settings.AsksGuestsToConfirmAdult()) << off;
        }
        // A word it doesn't know leaves it on.
        secrets->AddSecretTest(kConfirmAdultSetting, "nope");
        EXPECT_TRUE(settings.AsksGuestsToConfirmAdult());

        secrets->AddSecretTest(kStunUrlSetting, "off");
        EXPECT_EQ(settings.StunUrl(), "");
        secrets->AddSecretTest(kStunUrlSetting, " stun:stun.example.com:3478 ");
        EXPECT_EQ(settings.StunUrl(), "stun:stun.example.com:3478");
        secrets->AddSecretTest(kRelayUrlSetting, "https://turn.example.com");
        EXPECT_EQ(settings.RelayUrl(), "");
        secrets->AddSecretTest(kRelayUrlSetting, "turns:turn.example.com:5349");
        EXPECT_EQ(settings.RelayUrl(), "turns:turn.example.com:5349");
    });
}

}  // namespace
}  // namespace Live
