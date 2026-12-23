#include "business_logic/assistant/assistant_settings.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secret_values.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

TEST(AssistantSettingsTest, TheDefaults) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SettingsDefaults", [&](Transaction& transaction) {
        const AssistantSettings settings =
            LoadAssistantSettings(transaction, *Secrets::Test::MakeTestSecretsHelper());

        for (Tier tier : kTiers) {
            EXPECT_FALSE(settings.For(tier).enabled) << TierName(tier);
        }
        EXPECT_EQ(settings.For(Tier::Visitor).dailyMessages, 10);
        EXPECT_EQ(settings.For(Tier::Member).dailyMessages, 30);
        EXPECT_EQ(settings.For(Tier::Staff).dailyMessages, 100);
        EXPECT_EQ(settings.For(Tier::Admin).dailyMessages, 200);
        EXPECT_EQ(settings.For(Tier::Visitor).monthlyMessages, 30);
        EXPECT_EQ(settings.For(Tier::Member).monthlyMessages, 100);
        EXPECT_EQ(settings.For(Tier::Staff).monthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Admin).monthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Visitor).groupMonthlyMessages, 300);
        EXPECT_EQ(settings.For(Tier::Member).groupMonthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Staff).groupMonthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Admin).groupMonthlyMessages, std::nullopt);
        EXPECT_EQ(settings.monthlyBudgetCents, 2500);
        EXPECT_EQ(settings.retentionDays, 30);
        EXPECT_EQ(settings.displayName, "Help");
        EXPECT_EQ(settings.studioNotes, "");
        EXPECT_TRUE(settings.shareFlagged);
    });
}

// Loading falls back to these, so one that failed its own check would throw.
TEST(AssistantSettingsTest, EveryDefaultPassesItsOwnCheck) {
    int count = 0;
    Secrets::Values::FillInAssistantSecrets([&](std::string_view key, std::string_view value) {
        EXPECT_EQ(AssistantSettingProblem(key, value), "") << key;
        ++count;
    });
    EXPECT_EQ(count, 21);
}

TEST(AssistantSettingsTest, StoredValuesAreRead) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SettingsStored", [&](Transaction& transaction) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        for (const auto& [key, value] : std::vector<std::pair<std::string_view, std::string_view>>{
                 { Secrets::kAssistantEnabledForStaff, "true" },
                 { Secrets::kAssistantDailyMessagesStaff, "7" },
                 { Secrets::kAssistantMonthlyMessagesMember, "" },
                 { Secrets::kAssistantGroupMonthlyMessagesMember, "5000" },
                 { Secrets::kAssistantMonthlyBudgetCents, "0" },
                 { Secrets::kAssistantRetentionDays, "7" },
                 { Secrets::kAssistantDisplayName, "Ask us" },
                 { Secrets::kAssistantStudioNotes, "Park behind the building." },
                 { Secrets::kAssistantShareFlagged, "false" } }) {
            secrets->AddSecret(transaction, key, value);
        }

        const AssistantSettings settings = LoadAssistantSettings(transaction, *secrets);

        EXPECT_TRUE(settings.For(Tier::Staff).enabled);
        EXPECT_FALSE(settings.For(Tier::Admin).enabled) << "each switch is its own";
        EXPECT_EQ(settings.For(Tier::Staff).dailyMessages, 7);
        EXPECT_EQ(settings.For(Tier::Member).monthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Member).groupMonthlyMessages, 5000);
        EXPECT_EQ(settings.monthlyBudgetCents, 0);
        EXPECT_EQ(settings.retentionDays, 7);
        EXPECT_EQ(settings.displayName, "Ask us");
        EXPECT_EQ(settings.studioNotes, "Park behind the building.");
        EXPECT_FALSE(settings.shareFlagged);
    });
}

TEST(AssistantSettingsTest, EachRangeAtItsEdges) {
    struct Range {
        std::vector<std::string_view> keys;
        std::string_view belowMin;
        std::string_view min;
        std::string_view max;
        std::string_view aboveMax;
        bool mayBeEmpty;
    };
    const std::vector<Range> ranges = {
        { { Secrets::kAssistantMonthlyBudgetCents }, "-1", "0", "100000", "100001", false },
        { { Secrets::kAssistantRetentionDays }, "0", "1", "365", "366", false },
        { { Secrets::kAssistantDailyMessagesVisitor, Secrets::kAssistantDailyMessagesMember,
            Secrets::kAssistantDailyMessagesStaff, Secrets::kAssistantDailyMessagesAdmin },
          "0", "1", "1000", "1001", false },
        { { Secrets::kAssistantMonthlyMessagesVisitor, Secrets::kAssistantMonthlyMessagesMember,
            Secrets::kAssistantMonthlyMessagesStaff, Secrets::kAssistantMonthlyMessagesAdmin },
          "0", "1", "100000", "100001", true },
        { { Secrets::kAssistantGroupMonthlyMessagesVisitor, Secrets::kAssistantGroupMonthlyMessagesMember,
            Secrets::kAssistantGroupMonthlyMessagesStaff, Secrets::kAssistantGroupMonthlyMessagesAdmin },
          "0", "1", "1000000", "1000001", true },
    };
    for (const Range& range : ranges) {
        for (std::string_view key : range.keys) {
            EXPECT_EQ(AssistantSettingProblem(key, range.min), "") << key;
            EXPECT_EQ(AssistantSettingProblem(key, range.max), "") << key;
            EXPECT_NE(AssistantSettingProblem(key, range.belowMin), "") << key;
            EXPECT_NE(AssistantSettingProblem(key, range.aboveMax), "") << key;
            EXPECT_EQ(AssistantSettingProblem(key, "").empty(), range.mayBeEmpty) << key;
            for (std::string_view bad : { "ten", "5.5", " 5", "5 ", "+5", "99999999999999999999" }) {
                EXPECT_NE(AssistantSettingProblem(key, bad), "") << key << " '" << bad << "'";
            }
        }
    }
    EXPECT_EQ(AssistantSettingProblem(Secrets::kAssistantMonthlyMessagesStaff, "0"),
              "Must be a whole number from 1 to 100,000, or empty for no limit");
}

TEST(AssistantSettingsTest, ASwitchIsTrueOrFalse) {
    for (std::string_view key : {
             Secrets::kAssistantEnabledForAdmins, Secrets::kAssistantEnabledForStaff,
             Secrets::kAssistantEnabledForMembers, Secrets::kAssistantEnabledForVisitors,
             Secrets::kAssistantShareFlagged }) {
        EXPECT_EQ(AssistantSettingProblem(key, "true"), "") << key;
        EXPECT_EQ(AssistantSettingProblem(key, "false"), "") << key;
        for (std::string_view bad : { "", "on", "TRUE", "1" }) {
            EXPECT_NE(AssistantSettingProblem(key, bad), "") << key << " '" << bad << "'";
        }
    }
}

TEST(AssistantSettingsTest, TextIsMeasuredInCharactersNotBytes) {
    std::string accented;
    for (int i = 0; i < 40; ++i) {
        accented += "\xC3\xA9";
    }
    EXPECT_EQ(AssistantSettingProblem(Secrets::kAssistantDisplayName, accented), "");
    EXPECT_NE(AssistantSettingProblem(Secrets::kAssistantDisplayName, accented + "e"), "");
    EXPECT_NE(AssistantSettingProblem(Secrets::kAssistantDisplayName, ""), "");
    EXPECT_EQ(AssistantSettingProblem(Secrets::kAssistantStudioNotes, ""), "");
    EXPECT_EQ(AssistantSettingProblem(Secrets::kAssistantStudioNotes, std::string(2000, 'n')), "");
    EXPECT_NE(AssistantSettingProblem(Secrets::kAssistantStudioNotes, std::string(2001, 'n')), "");
}

TEST(AssistantSettingsTest, AnotherSettingIsNotOneOfThese) {
    EXPECT_NE(AssistantSettingProblem(Secrets::kMailServerName, "x"), "");
}

TEST(AssistantSettingsTest, ABadStoredValueReadsAsTheDefaultAndIsLoggedWithoutTheValue) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SettingsBad", [&](Transaction& transaction) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAssistantDailyMessagesMember, "lots-of-them");
        secrets->AddSecret(transaction, Secrets::kAssistantMonthlyMessagesMember, "0");
        secrets->AddSecret(transaction, Secrets::kAssistantEnabledForMembers, "yes");

        testing::internal::CaptureStdout();
        const AssistantSettings settings = LoadAssistantSettings(transaction, *secrets);
        const std::string log = testing::internal::GetCapturedStdout();

        EXPECT_EQ(settings.For(Tier::Member).dailyMessages, 30);
        EXPECT_EQ(settings.For(Tier::Member).monthlyMessages, 100);
        EXPECT_FALSE(settings.For(Tier::Member).enabled);
        EXPECT_THAT(log, HasSubstr("assistant_daily_messages_member"));
        EXPECT_THAT(log, HasSubstr("assistant_monthly_messages_member"));
        EXPECT_THAT(log, HasSubstr("assistant_enabled_for_members"));
        EXPECT_THAT(log, Not(HasSubstr("lots-of-them")));
    });
}

// From the database, where a missing row and an empty value are different: the
// first is nobody's choice, the second may be the studio's "no limit".
TEST(AssistantSettingsTest, AMissingRowReadsAsTheDefaultWithoutALogLine) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SettingsMissing", [&](Transaction& transaction) {
        transaction.RunSqlStatement("DELETE FROM config_secrets");
        const Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());

        testing::internal::CaptureStdout();
        const AssistantSettings settings = LoadAssistantSettings(transaction, *secrets);
        const std::string log = testing::internal::GetCapturedStdout();

        EXPECT_EQ(settings.For(Tier::Visitor).monthlyMessages, 30);
        EXPECT_EQ(settings.For(Tier::Member).monthlyMessages, 100);
        EXPECT_EQ(settings.For(Tier::Staff).monthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Visitor).groupMonthlyMessages, 300);
        EXPECT_EQ(settings.For(Tier::Member).groupMonthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Member).dailyMessages, 30);
        EXPECT_EQ(settings.monthlyBudgetCents, 2500);
        EXPECT_EQ(settings.displayName, "Help");
        EXPECT_THAT(log, Not(HasSubstr("assistant_")));
    });
}

TEST(AssistantSettingsTest, AStoredEmptyValueIsNoLimitWhereItMayBeAndLoggedWhereItMayNot) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SettingsEmpty", [&](Transaction& transaction) {
        const Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        for (std::string_view key : {
                 Secrets::kAssistantMonthlyMessagesMember, Secrets::kAssistantGroupMonthlyMessagesVisitor,
                 Secrets::kAssistantDailyMessagesMember, Secrets::kAssistantDisplayName }) {
            secrets->AddSecret(transaction, key, "");
        }

        testing::internal::CaptureStdout();
        const AssistantSettings settings = LoadAssistantSettings(transaction, *secrets);
        const std::string log = testing::internal::GetCapturedStdout();

        EXPECT_EQ(settings.For(Tier::Member).monthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Visitor).groupMonthlyMessages, std::nullopt);
        EXPECT_EQ(settings.For(Tier::Member).dailyMessages, 30);
        EXPECT_EQ(settings.displayName, "Help");
        EXPECT_THAT(log, HasSubstr("assistant_daily_messages_member"));
        EXPECT_THAT(log, HasSubstr("assistant_display_name"));
        EXPECT_THAT(log, Not(HasSubstr("assistant_monthly_messages_member")));
        EXPECT_THAT(log, Not(HasSubstr("assistant_group_monthly_messages_visitor")));
    });
}

}  // namespace
}  // namespace Assistant
