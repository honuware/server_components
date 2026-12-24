#include "password_policy.h"

#include <memory>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "leaked_password_checker_test_util.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"
#include "util/http/http_client_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Auth {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

const PersonInfo kNobody{};
// Meets every rule but the mix.
constexpr std::string_view kGood = "violet harbour kettle";

// The code of the first rule not met, or "" when they all are.
std::string CodeFor(
    const PasswordRules& rules, std::string_view password, const PersonInfo& person = kNobody) {
    const auto problem = PasswordPolicy(rules).Check(password, person);
    return problem ? problem->code : "";
}

std::string SentenceFor(const PasswordRules& rules, std::string_view password) {
    const auto problem = PasswordPolicy(rules).Check(password, kNobody);
    return problem ? problem->sentence : "";
}

PasswordRules LengthOf(std::int64_t minLength) {
    PasswordRules rules;
    rules.minLength = minLength;
    return rules;
}

std::string Repeat(const std::string& text, int times) {
    std::string repeated;
    for (int i = 0; i < times; ++i) repeated += text;
    return repeated;
}

TEST(PasswordPolicyTest, FifteenCharactersAreEnoughAndFourteenAreNot) {
    const PasswordRules rules;
    EXPECT_EQ(CodeFor(rules, "violet harbou"), "too_short");
    EXPECT_EQ(CodeFor(rules, "violet harbour"), "too_short");
    EXPECT_EQ(CodeFor(rules, "violet harbours"), "");
    EXPECT_EQ(CodeFor(rules, ""), "too_short");
    EXPECT_EQ(SentenceFor(rules, "violet harbour"),
              "Use at least 15 characters. Three or four random words work well.");
}

TEST(PasswordPolicyTest, TheStudiosOwnLengthIsUsedAndSaid) {
    EXPECT_EQ(CodeFor(LengthOf(8), "violeth"), "too_short");
    EXPECT_EQ(CodeFor(LengthOf(8), "violetha"), "");
    EXPECT_EQ(SentenceFor(LengthOf(8), "violeth"),
              "Use at least 8 characters. Three or four random words work well.");
    EXPECT_EQ(CodeFor(LengthOf(1), "pass"), "");
    EXPECT_EQ(CodeFor(LengthOf(1), "x"), "");
    EXPECT_EQ(SentenceFor(LengthOf(1), ""),
              "Use at least 1 character. Three or four random words work well.");
}

TEST(PasswordPolicyTest, AHundredAndTwentyEightCharactersAreAllowedAndOneMoreIsNot) {
    const PasswordRules rules;
    EXPECT_EQ(CodeFor(rules, Repeat("ab", 64)), "");
    EXPECT_EQ(CodeFor(rules, Repeat("ab", 64) + "c"), "too_long");
    EXPECT_EQ(SentenceFor(rules, Repeat("ab", 64) + "c"), "Use at most 128 characters.");
}

TEST(PasswordPolicyTest, CharactersAreCountedNotBytes) {
    const PasswordRules rules;
    // Two, three and four bytes each.
    for (const std::string character : { "\xC3\xA9", "\xE7\x8C\xAB", "\xF0\x9F\x90\x88" }) {
        SCOPED_TRACE(character);
        EXPECT_EQ(CodeFor(rules, Repeat(character, 14)), "too_short");
        EXPECT_EQ(CodeFor(rules, Repeat(character, 15)), "");
        EXPECT_EQ(CodeFor(rules, Repeat(character, 128)), "");
        EXPECT_EQ(CodeFor(rules, Repeat(character, 129)), "too_long");
    }
    // Bytes that aren't text count one each, a cut-off character's included.
    EXPECT_EQ(CodeFor(rules, Repeat("\x80", 15)), "");
    EXPECT_EQ(CodeFor(rules, Repeat("\x80", 129)), "too_long");
    EXPECT_EQ(CodeFor(LengthOf(4), "ab\xE7\x8C"), "");
}

TEST(PasswordPolicyTest, SpacesCountAndNothingIsTrimmed) {
    EXPECT_EQ(CodeFor(PasswordRules(), "  violet harb  "), "");
    EXPECT_EQ(CodeFor(LengthOf(8), " password"), "") << "with the space, it isn't the common one";
}

TEST(PasswordPolicyTest, ACommonPasswordIsRefusedWhateverItsCase) {
    const PasswordRules rules = LengthOf(8);
    EXPECT_EQ(CodeFor(rules, "password"), "common");
    EXPECT_EQ(CodeFor(rules, "PassWord"), "common");
    EXPECT_EQ(CodeFor(rules, "1234567890"), "common");
    EXPECT_EQ(CodeFor(rules, "password of mine"), "");
    EXPECT_EQ(SentenceFor(rules, "password"),
              "That's one of the most common passwords. Please choose another.");
}

TEST(PasswordPolicyTest, TheWholeAddressItsFirstPartAndEachNameAreRefused) {
    const PasswordRules rules;
    const PersonInfo person{ "river.song@example.com", "Melody", "Pond" };
    EXPECT_EQ(CodeFor(rules, "my river.song@example.com!", person), "contains_name");
    EXPECT_EQ(CodeFor(rules, "RIVER.SONG is my password", person), "contains_name");
    EXPECT_EQ(CodeFor(rules, "a melody at midnight", person), "contains_name");
    EXPECT_EQ(CodeFor(rules, "ducks on the pONd today", person), "contains_name");
    EXPECT_EQ(CodeFor(rules, "example.com harbour", person), "") << "the domain is nobody's name";
    EXPECT_EQ(CodeFor(rules, "river and a song", person), "");
    EXPECT_EQ(CodeFor(rules, kGood, person), "");
    EXPECT_EQ(PasswordPolicy(rules).Check("a melody at midnight", person)->sentence,
              "Don't use your name or email address in your password.");
}

TEST(PasswordPolicyTest, ANameOfThreeCharactersBlocksNothing) {
    const PasswordRules rules;
    EXPECT_EQ(CodeFor(rules, "also always altogether", { "al@example.com", "Al", "Way" }), "");
    EXPECT_EQ(CodeFor(rules, "also always altogether", { "", "Alwa", "" }), "contains_name");
    // Three characters, though six bytes.
    EXPECT_EQ(CodeFor(rules, "\xC3\xA9\xC3\xA9\xC3\xA9 violet harbour",
                      { "", "\xC3\xA9\xC3\xA9\xC3\xA9", "" }), "");
    EXPECT_EQ(CodeFor(rules, kGood, { "", "    ", "" }), "") << "spaces aren't a name";
}

TEST(PasswordPolicyTest, ANameIsFoundWhateverItsAlphabetsCaseAndTheSpacesAroundIt) {
    const auto code = [](std::string_view password, const std::string& name) {
        const auto problem = PasswordPolicy::CheckName(password, { "", name, "" });
        return problem ? problem->code : std::string();
    };
    EXPECT_EQ(code("my \xC3\xA9lodie password", "\xC3\x89LODIE"), "contains_name");
    EXPECT_EQ(code("my \xC5\x81ukasz password", "\xC5\x82ukasz"), "contains_name");
    EXPECT_EQ(code("my \xC5\xBB" "aneta password", "\xC5\xBC" "aneta"), "contains_name");
    // Cyrillic Иван and иван, Greek Νικος and νικος.
    EXPECT_EQ(code("x \xD0\xB8\xD0\xB2\xD0\xB0\xD0\xBD", "\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD"),
              "contains_name");
    EXPECT_EQ(code("x \xCE\xBD\xCE\xB9\xCE\xBA\xCE\xBF\xCF\x82",
                   "\xCE\x9D\xCE\xB9\xCE\xBA\xCE\xBF\xCF\x82"), "contains_name");
    EXPECT_EQ(code("ask melody anything", "  Melody "), "contains_name");
    EXPECT_FALSE(PasswordPolicy::CheckName(
        std::string(kGood), { "river@example.com", "Melody", "Pond" }));
}

TEST(PasswordPolicyTest, AMixIsAskedForOnlyWhenTheStudioWantsOne) {
    PasswordRules rules;
    EXPECT_EQ(CodeFor(rules, "violetharbourkettle"), "");
    rules.requireMix = true;
    EXPECT_EQ(CodeFor(rules, "violet harbour 7"), "needs_mix");
    EXPECT_EQ(CodeFor(rules, "Violet harbour kettle"), "needs_mix");
    EXPECT_EQ(CodeFor(rules, "Violetharbour777"), "needs_mix");
    EXPECT_EQ(CodeFor(rules, "Violetharbour77!"), "");
    EXPECT_EQ(CodeFor(rules, "Violet harbour 7"), "") << "a space is a symbol";
    EXPECT_EQ(CodeFor(rules, "\xC3\x89" "tude sept 7777"), "") << "so is an accented capital a capital";
    EXPECT_EQ(CodeFor(rules, "Violetharbour77\xC2\xA3"), "") << "and a pound sign a symbol";
    EXPECT_EQ(CodeFor(rules, "Violetharbour77\xC3\xA9"), "needs_mix");
    EXPECT_EQ(SentenceFor(rules, kGood), "Use an upper-case letter, a number and a symbol.");
}

TEST(PasswordPolicyTest, ALeakedPasswordIsRefused) {
    auto checker = std::make_shared<Auth::Test::StandInLeakedPasswordChecker>();
    checker->leaked = { std::string(kGood) };
    const PasswordPolicy policy(PasswordRules(), checker);

    const auto problem = policy.Check(kGood, kNobody);
    ASSERT_TRUE(problem);
    EXPECT_EQ(problem->code, "leaked");
    EXPECT_EQ(problem->sentence,
              "That password has appeared in a data leak elsewhere. Please choose another.");
    EXPECT_FALSE(policy.Check("Violet harbour kettle", kNobody));
    EXPECT_THAT(checker->asked, ElementsAre(kGood, "Violet harbour kettle"));
}

TEST(PasswordPolicyTest, TheLeakCheckRunsLastAndOnlyWhenItIsOn) {
    auto checker = std::make_shared<Auth::Test::StandInLeakedPasswordChecker>();
    PasswordRules rules;
    rules.requireMix = true;
    const PasswordPolicy policy(rules, checker);
    EXPECT_TRUE(policy.Check("short", kNobody));
    EXPECT_TRUE(policy.Check(Repeat("ab", 65), kNobody));
    EXPECT_TRUE(policy.Check("melody at midnight", { "", "Melody", "" }));
    EXPECT_TRUE(policy.Check(kGood, kNobody));
    EXPECT_THAT(checker->asked, IsEmpty());

    PasswordRules off;
    off.checkLeaked = false;
    EXPECT_FALSE(PasswordPolicy(off, checker).Check(kGood, kNobody));
    EXPECT_THAT(checker->asked, IsEmpty());
}

TEST(PasswordPolicyTest, ALeakServiceThatTimesOutStopsNobody) {
    auto http = Http::Test::MakeTestHttpClient();
    http->QueueError("CURL error: Timeout was reached");
    const PasswordPolicy policy(
        PasswordRules(), std::make_shared<PwnedPasswordsChecker>(http));
    EXPECT_FALSE(policy.Check(kGood, kNobody));
    EXPECT_EQ(http->GetRequestCount(), 1u);
}

TEST(PasswordPolicyTest, LoadPasswordRulesReadsTheSettings) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PasswordRulesRead", [&](Transaction& transaction) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecretTest(Secrets::kAuthPasswordMinLength, "12");
        secrets->AddSecretTest(Secrets::kAuthPasswordCheckLeaked, "false");
        secrets->AddSecretTest(Secrets::kAuthPasswordRequireMix, "true");
        PasswordRules rules = LoadPasswordRules(transaction, secrets);
        EXPECT_EQ(rules.minLength, 12);
        EXPECT_FALSE(rules.checkLeaked);
        EXPECT_TRUE(rules.requireMix);

        for (const std::string length : { "1", "128" }) {
            secrets->AddSecretTest(Secrets::kAuthPasswordMinLength, length);
            EXPECT_EQ(LoadPasswordRules(transaction, secrets).minLength, std::stoll(length));
        }
    });
}

TEST(PasswordPolicyTest, AMissingOrBadSettingReadsAsItsDefault) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PasswordRulesDefaults", [&](Transaction& transaction) {
        const auto expectDefaults = [&](const Secrets::SecretsHelperPtr& secrets) {
            const PasswordRules rules = LoadPasswordRules(transaction, secrets);
            EXPECT_EQ(rules.minLength, 15);
            EXPECT_TRUE(rules.checkLeaked);
            EXPECT_FALSE(rules.requireMix);
        };
        // The real helper, over a database that has none of the rows.
        transaction.RunSqlStatement(
            "DELETE FROM config_secrets WHERE name LIKE 'auth_password_%'");
        expectDefaults(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));

        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        for (const std::string bad : { "", "0", "129", "-5", "15.5", "8 ", "lots",
                                       "99999999999999999999" }) {
            SCOPED_TRACE(bad);
            secrets->AddSecretTest(Secrets::kAuthPasswordMinLength, bad);
            secrets->AddSecretTest(Secrets::kAuthPasswordCheckLeaked, bad);
            secrets->AddSecretTest(Secrets::kAuthPasswordRequireMix, bad);
            expectDefaults(secrets);
        }
    });
}

// The rules are for choosing a password, so the ones people already have work on.
TEST(PasswordPolicyTest, AnAccountWithAnOldShortPasswordStillSignsIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PasswordRulesOldAccount", [&](Transaction& transaction) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecretTest(Secrets::kAuthPasswordMinLength, "15");
        secrets->AddSecretTest(Secrets::kAuthPasswordCheckLeaked, "true");
        PersonHelper personHelper(testDb.GetDatabaseHelper());
        personHelper.CreateFullyValidatedUser(
            transaction, PersonInfo{ "old@example.com", "Olive", "Smith" }, "pass");

        EXPECT_TRUE(personHelper.LoginPerson(
            transaction, secrets, "old@example.com", "pass").success);
        EXPECT_EQ(CodeFor(LoadPasswordRules(transaction, secrets), "pass"), "too_short");
    });
}

}  // namespace
}  // namespace Auth
