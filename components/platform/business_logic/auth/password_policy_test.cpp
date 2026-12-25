#include "password_policy.h"

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>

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

// `points` in UTF-8, for letters that are clearer by their numbers.
std::string Utf8(std::u32string_view points) {
    std::string text;
    for (const char32_t c : points) {
        if (c < 0x80) {
            text += static_cast<char>(c);
        } else if (c < 0x800) {
            text += static_cast<char>(0xC0 | (c >> 6));
            text += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            text += static_cast<char>(0xE0 | (c >> 12));
            text += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            text += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return text;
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

// Capitals that aren't the usual distance from their small letters, or are in a
// block of their own.
TEST(PasswordPolicyTest, EveryAlphabetsOwnCapitalsAreCapitals) {
    PasswordRules mix;
    mix.requireMix = true;
    struct Letters {
        std::string_view of;
        std::u32string_view capitals;
        std::u32string_view small;
    };
    for (const auto& [of, capitals, small] : std::initializer_list<Letters>{
        { "Romanian", U"\u0102\u00C2\u00CE\u0218\u021A\u015E\u0162",
          U"\u0103\u00E2\u00EE\u0219\u021B\u015F\u0163" },
        { "Vietnamese", U"\u0102\u00C2\u0110\u00CA\u00D4\u01A0\u01AF\u1EA0\u1EBE\u1EDC\u1EEE\u1EF2\u1EF8",
          U"\u0103\u00E2\u0111\u00EA\u00F4\u01A1\u01B0\u1EA1\u1EBF\u1EDD\u1EEF\u1EF3\u1EF9" },
        { "Ukrainian", U"\u0490\u0404\u0406\u0407\u0416\u0429\u042C\u042E\u042F",
          U"\u0491\u0454\u0456\u0457\u0436\u0449\u044C\u044E\u044F" },
        { "Serbian and Macedonian", U"\u0402\u0408\u0409\u040A\u040B\u040F\u0403\u040C\u0405\u0400\u040D",
          U"\u0452\u0458\u0459\u045A\u045B\u045F\u0453\u045C\u0455\u0450\u045D" },
        { "Kazakh and Tatar", U"\u04D8\u0492\u049A\u04A2\u04E8\u04B0\u04AE\u04BA\u04C0\u04C1",
          U"\u04D9\u0493\u049B\u04A3\u04E9\u04B1\u04AF\u04BB\u04CF\u04C2" },
        { "Greek", U"\u0386\u0388\u0389\u038A\u038C\u038E\u038F\u03AA\u03AB\u0391\u03A9",
          U"\u03AC\u03AD\u03AE\u03AF\u03CC\u03CD\u03CE\u03CA\u03CB\u03B1\u03C9" },
        { "Greek with older accents", U"\u1F08\u1F19\u1F28\u1F38\u1F48\u1F59\u1F68\u1FBA\u1FC8\u1FCC\u1FD8\u1FEC\u038F",
          U"\u1F00\u1F11\u1F20\u1F30\u1F40\u1F51\u1F60\u1F70\u1F72\u1FC3\u1FD0\u1FE5\u03CE" },
        { "Croatian digraphs", U"\u01C4\u01C5\u01C7\u01C8\u01CA\u01CB",
          U"\u01C6\u01C6\u01C9\u01C9\u01CC\u01CC" },
        { "Azerbaijani and Hausa", U"\u018F\u0181\u018A\u0198\u01B3",
          U"\u0259\u0253\u0257\u0199\u01B4" },
        { "Polish, Czech and Turkish", U"\u0141\u017B\u0179\u0158\u010E\u0164\u016E\u011E\u015E\u00C7",
          U"\u0142\u017C\u017A\u0159\u010F\u0165\u016F\u011F\u015F\u00E7" },
        { "Welsh, Icelandic and German", U"\u0174\u0176\u0178\u00DE\u00D0\u1E9E",
          U"\u0175\u0177\u00FF\u00FE\u00F0\u00DF" },
        { "Pinyin and Livonian", U"\u01CD\u01CF\u01D1\u01D3\u01D9\u022A\u0230",
          U"\u01CE\u01D0\u01D2\u01D4\u01DA\u022B\u0231" },
    }) {
        ASSERT_EQ(capitals.size(), small.size()) << of;
        for (std::size_t i = 0; i < capitals.size(); ++i) {
            SCOPED_TRACE(std::string(of) + ", letter " + std::to_string(i));
            const std::string capital = Utf8(capitals.substr(i, 1));
            const std::string smallOne = Utf8(small.substr(i, 1));
            EXPECT_EQ(CodeFor(PasswordRules(), "violet " + smallOne + "nna harbour",
                              { "", capital + "nna", "" }), "contains_name");
            EXPECT_EQ(CodeFor(PasswordRules(), "violet " + capital + "nna harbour",
                              { "", "", smallOne + "nna" }), "contains_name");
            EXPECT_EQ(CodeFor(mix, capital + "nna harbour 777"), "");
            EXPECT_EQ(CodeFor(mix, smallOne + "nna harbour 777"), "needs_mix");
        }
    }
    // Stefan with its Romanian comma, and the Greek Anna, inside whole phrases.
    EXPECT_EQ(CodeFor(PasswordRules(), Utf8(U"parola lui \u0219tefan"),
                      { "", Utf8(U"\u0218tefan"), "" }), "contains_name");
    EXPECT_EQ(CodeFor(PasswordRules(),
                      Utf8(U"\u03BA\u03B1\u03BB\u03B7\u03BC\u03AD\u03C1\u03B1 "
                           U"\u03AC\u03BD\u03BD\u03B1 \u03BC\u03BF\u03C5"),
                      { "", Utf8(U"\u0386\u03BD\u03BD\u03B1"), "" }), "contains_name");
}

// Nikos: in capitals, and in small letters with the sigma that ends a word.
TEST(PasswordPolicyTest, AGreekNameEndingInSigmaIsFoundInCapitalsAndInSmallLetters) {
    const std::string capitals = Utf8(U"\u039D\u038A\u039A\u039F\u03A3");
    const std::string small = Utf8(U"\u03BD\u03AF\u03BA\u03BF\u03C2");
    EXPECT_EQ(CodeFor(PasswordRules(), "violet " + capitals + " harbour", { "", small, "" }),
              "contains_name");
    EXPECT_EQ(CodeFor(PasswordRules(), "violet " + small + " harbour", { "", capitals, "" }),
              "contains_name");
    PasswordRules mix;
    mix.requireMix = true;
    EXPECT_EQ(CodeFor(mix, small + " harbour 777"), "needs_mix")
        << "a small sigma is no capital, wherever it is";
}

// The Turkish dotless i has the plain I for its capital, as the dotted one has
// everywhere else.
TEST(PasswordPolicyTest, ANameWithADotlessIIsFoundInCapitalsAndInSmallLetters) {
    struct Name {
        std::u32string_view typed;
        std::u32string_view capitals;
        std::u32string_view small;
    };
    for (const auto& [typed, capitals, small] : std::initializer_list<Name>{
        { U"Y\u0131ld\u0131z", U"YILDIZ", U"y\u0131ld\u0131z" },
        { U"Ayd\u0131n", U"AYDIN", U"ayd\u0131n" },
        { U"I\u015F\u0131k", U"I\u015EIK", U"\u0131\u015F\u0131k" },
    }) {
        SCOPED_TRACE(Utf8(typed));
        for (const std::u32string_view name : { typed, capitals, small }) {
            for (const std::u32string_view inPassword : { typed, capitals, small }) {
                EXPECT_EQ(CodeFor(PasswordRules(), Utf8(inPassword) + " harbour kettle",
                                  { "", "", Utf8(name) }), "contains_name")
                    << Utf8(name) << " in " << Utf8(inPassword);
            }
        }
    }
    PasswordRules mix;
    mix.requireMix = true;
    EXPECT_EQ(CodeFor(mix, Utf8(U"\u0131") + "nna harbour 777"), "needs_mix")
        << "it is no capital";
}

// The other small letters that share a capital with a more usual one.
TEST(PasswordPolicyTest, SmallLettersWithTheOneCapitalAreTheSameInAName) {
    const std::u32string_view capitals =
        U"\u039CSI\u03A3\u0392\u0398\u03A6\u03A0\u039A\u03A1\u0395\u1E60\u0399";
    const std::u32string_view small =
        U"\u00B5\u017F\u0131\u03C2\u03D0\u03D1\u03D5\u03D6\u03F0\u03F1\u03F5\u1E9B\u1FBE";
    ASSERT_EQ(capitals.size(), small.size());
    for (std::size_t i = 0; i < capitals.size(); ++i) {
        SCOPED_TRACE("letter " + std::to_string(i));
        const std::string capital = Utf8(capitals.substr(i, 1)) + "nna";
        const std::string smallOne = Utf8(small.substr(i, 1)) + "nna";
        EXPECT_EQ(CodeFor(PasswordRules(), "violet " + capital + " harbour",
                          { "", smallOne, "" }), "contains_name");
        EXPECT_EQ(CodeFor(PasswordRules(), "violet " + smallOne + " harbour",
                          { "", capital, "" }), "contains_name");
    }
}

// The German sharp s is SS in capitals.
TEST(PasswordPolicyTest, ANameWithASharpSIsFoundInCapitalsAndInSmallLetters) {
    const std::string typed = Utf8(U"Wei\u00DF");
    for (const std::string& name : { typed, std::string("WEISS"), Utf8(U"WEI\u1E9E") }) {
        for (const std::string& inPassword : { typed, std::string("WEISS"), Utf8(U"WEI\u1E9E") }) {
            EXPECT_EQ(CodeFor(PasswordRules(), "violet " + inPassword + " harbour",
                              { "", "", name }), "contains_name") << name << " in " << inPassword;
        }
    }
    // Three characters, however many its capitals are.
    EXPECT_EQ(CodeFor(PasswordRules(), Utf8(U"violet vo\u00DF harbour"),
                      { "", "", Utf8(U"Vo\u00DF") }), "");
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
