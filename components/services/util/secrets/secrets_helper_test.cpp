#include "secrets_helper.h"
#include "secrets_helper_test_util.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <sodium.h>

#include "secrets_at_rest.h"
#include "secret_keys.h"
#include "secret_values.h"
#include "sql_util/database_common.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/json_value_matcher.h"
#include "test/src/util/table_matcher.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "test/src/util/test_helper.h"
#include "sql_util/table_helpers/config_secrets.h"

namespace Secrets {
namespace {

// VAMP Phase 22: sign-in with Google and Microsoft is off by default, and no
// client ID, client secret or shared address is compiled in.
TEST(SecretsHelperTest, ExternalSignInIsOffAndShipsNoCredentials) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kExternalSignIn), "off");
    for (std::string_view key : {
             Secrets::kExternalSignInAddress,
             Secrets::kExternalSignInGoogleClientId,
             Secrets::kExternalSignInGoogleClientSecret,
             Secrets::kExternalSignInMicrosoftClientId,
             Secrets::kExternalSignInMicrosoftClientSecret }) {
        EXPECT_EQ(secrets->LookupSecretTest(key), "")
            << key << ": a real credential must never be a compiled-in default";
    }
}

TEST(SecretsHelperTest, ASiteStartsWithTheRealPasswordRulesAndATestWithEasyOnes) {
    KeyValueTable defaults;
    Secrets::Values::FillInSecretsString(
        [&](const std::string& key, const std::string& value) { defaults[key] = value; });
    EXPECT_EQ(defaults.at(std::string(Secrets::kAuthPasswordMinLength)), "15");
    EXPECT_EQ(defaults.at(std::string(Secrets::kAuthPasswordCheckLeaked)), "true");
    EXPECT_EQ(defaults.at(std::string(Secrets::kAuthPasswordRequireMix)), "false");

    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAuthPasswordMinLength), "1");
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAuthPasswordCheckLeaked), "false")
        << "no test may reach the internet";
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAuthPasswordRequireMix), "false");
}

// Helpdesk Phase 2: a new site's assistant is off for everyone and has a
// budget, so it costs nothing until the studio turns it on.
TEST(SecretsHelperTest, TheAssistantIsOffForEveryoneAndHasABudget) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    for (std::string_view key : {
             Secrets::kAssistantEnabledForAdmins,
             Secrets::kAssistantEnabledForStaff,
             Secrets::kAssistantEnabledForMembers,
             Secrets::kAssistantEnabledForVisitors }) {
        EXPECT_EQ(secrets->LookupSecretTest(key), "false") << key;
    }
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAssistantMonthlyBudgetCents), "2500");
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAssistantIncludedMessages), "0");
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAssistantExtraChargeLimitCents), "0")
        << "nobody is charged for more than they chose";
}

TEST(SecretsHelperTest, LookupSecretBasic) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("SecretsHelperTest.LookupSecretBasic", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        TableHelpers::ConfigSecrets configSecrets(databaseHelper);
        configSecrets.AddSecret(transaction, "test1", "value1");
        configSecrets.AddSecret(transaction, "test2", "value2");

        SecretsHelperPtr secretsHelper = MakeSecretsHelper(databaseHelper);
        ASSERT_EQ(secretsHelper->LookupSecret(transaction, "test1"), "value1");
        ASSERT_EQ(secretsHelper->LookupSecret(transaction, "test2"), "value2");
        });
}

TEST(SecretsHelperTest, AddSecretBasic) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("SecretsHelperTest.AddSecretBasic", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        SecretsHelperPtr secretsHelper = MakeSecretsHelper(databaseHelper);
        secretsHelper->AddSecret(transaction, "test1", "value1");
        secretsHelper->AddSecret(transaction, "test2", "value2");

        TableHelpers::ConfigSecrets configSecrets(databaseHelper);

        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test1"), "value1");
        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test2"), "value2");
        });
}

TEST(SecretsHelperTest, AddLookupSecretTestUtil) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("SecretsHelperTest.AddLookupSecretTestUtil", [&](Transaction& transaction) {
        SecretsHelperPtr secretsHelper = Secrets::Test::MakeTestSecretsHelper();

        secretsHelper->AddSecret(transaction, "test1", "value1");
        secretsHelper->AddSecret(transaction, "test2", "value2");

        ASSERT_EQ(secretsHelper->LookupSecret(transaction, "test1"), "value1");
        ASSERT_EQ(secretsHelper->LookupSecret(transaction, "test2"), "value2");
        });
}

// NOTE: the app scheduling / class-checkin secret DEFAULT VALUES that used to be
// asserted here are app-domain (no framework equivalent), and are verified
// app-side in app_secret_values_test.cpp
// (AppSecretValuesTest.RegistersDomainKeyDefaults). A framework-only build
// registers no app defaults, so asserting those specific values does not belong in
// this component test.

// =====================================================================
// Phase 8.1 of the security review: at-rest encryption.
//
// When MakeSecretsHelper is called with a SecretsAtRest, the helper
// transparently encrypts on write and decrypts on read. Callers
// continue to see plaintext; the database column holds ciphertext.
// =====================================================================

namespace {

::Secrets::SecretsAtRestPtr MakeTestSecretsAtRest() {
    Blob key(crypto_secretbox_KEYBYTES, std::byte{0x42});
    return std::make_shared<::Secrets::SecretsAtRest>(key);
}

}  // namespace

TEST(SecretsHelperTest, AtRestEncryptsValueOnDisk) {
    // The plaintext must NOT appear in the underlying config_secrets
    // row when at-rest encryption is wired in.
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.AtRestEncryptsValueOnDisk",
        [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
        auto atRest = MakeTestSecretsAtRest();
        auto secretsHelper = MakeSecretsHelper(databaseHelper, atRest);

        const std::string plain = "hunter2-do-not-leak";
        secretsHelper->AddSecret(transaction, "square_access_token", plain);

        // Read the raw row directly via the table helper (which does
        // NOT decrypt) — confirm the ciphertext is on disk and the
        // plaintext is absent.
        TableHelpers::ConfigSecrets configSecrets(databaseHelper);
        std::string raw = configSecrets.LookupSecret(
            transaction, "square_access_token");
        EXPECT_TRUE(::Secrets::SecretsAtRest::IsEncrypted(raw))
            << "AddSecret with at-rest helper must produce a v1: prefix";
        EXPECT_EQ(raw.find(plain), std::string::npos)
            << "raw row must NOT contain the plaintext anywhere";
    });
}

TEST(SecretsHelperTest, AtRestRoundTripsThroughLookup) {
    // Caller sees plaintext. The encryption is fully internal.
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.AtRestRoundTripsThroughLookup",
        [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
        auto atRest = MakeTestSecretsAtRest();
        auto secretsHelper = MakeSecretsHelper(databaseHelper, atRest);

        secretsHelper->AddSecret(transaction, "k", "the-actual-value");
        EXPECT_EQ(secretsHelper->LookupSecret(transaction, "k"),
                  "the-actual-value");
    });
}

// Beta feedback 9.2 — LookupSecrets answers what LookupSecret would, name by
// name, decrypting on the way out.
TEST(SecretsHelperTest, LookupSecretsMatchesLookupSecretAndDecrypts) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.LookupSecretsMatchesLookupSecretAndDecrypts",
        [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
        auto secretsHelper = MakeSecretsHelper(databaseHelper, MakeTestSecretsAtRest());
        secretsHelper->AddSecret(transaction, "many_a", "first value");
        secretsHelper->AddSecret(transaction, "many_b", "second value");
        // A plaintext row from before encryption still reads back.
        TableHelpers::ConfigSecrets(databaseHelper)
            .AddSecret(transaction, "many_plain", "legacy");

        KeyValueTable values = secretsHelper->LookupSecrets(
            transaction, {"many_a", "many_b", "many_plain", "many_missing"});
        EXPECT_EQ(values.at("many_a"), "first value");
        EXPECT_EQ(values.at("many_b"), "second value");
        EXPECT_EQ(values.at("many_plain"), "legacy");
        EXPECT_EQ(values.at("many_missing"), "");
        for (const auto& [name, value] : values) {
            EXPECT_EQ(value, secretsHelper->LookupSecret(transaction, name)) << name;
        }
    });
}

TEST(SecretsHelperTest, LookupSecretsOnTheTestDouble) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.LookupSecretsOnTheTestDouble", [&](Transaction& transaction) {
        SecretsHelperPtr secretsHelper = Secrets::Test::MakeTestSecretsHelper();
        secretsHelper->AddSecret(transaction, "double_a", "a");
        KeyValueTable values =
            secretsHelper->LookupSecrets(transaction, {"double_a", "double_missing"});
        EXPECT_EQ(values.at("double_a"), "a");
        EXPECT_EQ(values.at("double_missing"), "");
    });
}

// Both the database's helper, which decrypts, and the test double.
TEST(SecretsHelperTest, LookupStoredSecretsLeavesOutOnlyTheNamesNobodyStored) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.LookupStoredSecrets", [&](Transaction& transaction) {
        for (const SecretsHelperPtr& secretsHelper : std::vector<SecretsHelperPtr>{
                 MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper(), MakeTestSecretsAtRest()),
                 Secrets::Test::MakeTestSecretsHelper() }) {
            secretsHelper->AddSecret(transaction, "stored_a", "a");
            secretsHelper->AddSecret(transaction, "stored_empty", "");
            KeyValueTable values = secretsHelper->LookupStoredSecrets(
                transaction, {"stored_a", "stored_empty", "stored_missing"});
            EXPECT_EQ(values.size(), 2u);
            EXPECT_EQ(values.at("stored_a"), "a");
            EXPECT_EQ(values.at("stored_empty"), "");
        }
    });
}

TEST(SecretsHelperTest, AtRestPassthroughForLegacyPlaintext) {
    // Phase 8.1c migration window: rows seeded by
    // PopulateConfigSecrets are plaintext until the migration pass
    // re-encrypts them. The helper must continue to return
    // plaintext for those rows so the read path doesn't break
    // between database init and migration.
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.AtRestPassthroughForLegacyPlaintext",
        [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        // Seed a plaintext row directly via the table helper (mimics
        // PopulateConfigSecrets / pre-migration rows).
        TableHelpers::ConfigSecrets configSecrets(databaseHelper);
        configSecrets.AddSecret(transaction, "legacy_key", "legacy-plain-value");

        auto atRest = MakeTestSecretsAtRest();
        auto secretsHelper = MakeSecretsHelper(databaseHelper, atRest);
        EXPECT_EQ(secretsHelper->LookupSecret(transaction, "legacy_key"),
                  "legacy-plain-value");
    });
}

TEST(SecretsHelperTest, NullAtRestPreservesPlaintextBehavior) {
    // The seed-time bootstrap (PopulateConfigSecrets) constructs
    // the helper with secretsAtRest=nullptr. Confirm that path is
    // the pre-Phase-8 plaintext write/read.
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.NullAtRestPreservesPlaintextBehavior",
        [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
        auto secretsHelper = MakeSecretsHelper(databaseHelper, /*atRest=*/nullptr);

        secretsHelper->AddSecret(transaction, "k", "plain-on-disk");

        TableHelpers::ConfigSecrets configSecrets(databaseHelper);
        std::string raw = configSecrets.LookupSecret(transaction, "k");
        EXPECT_EQ(raw, "plain-on-disk")
            << "with null SecretsAtRest the row must be the literal plaintext";
        EXPECT_FALSE(::Secrets::SecretsAtRest::IsEncrypted(raw));
    });
}

TEST(SecretsHelperTest, AtRestUsesFreshNonceAcrossWrites) {
    // Two AddSecret calls with the same plaintext must produce
    // different ciphertexts on disk — without per-write randomness
    // an attacker could correlate equal values across rows.
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "SecretsHelperTest.AtRestUsesFreshNonceAcrossWrites",
        [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
        auto atRest = MakeTestSecretsAtRest();
        auto secretsHelper = MakeSecretsHelper(databaseHelper, atRest);

        secretsHelper->AddSecret(transaction, "k1", "duplicate-value");
        secretsHelper->AddSecret(transaction, "k2", "duplicate-value");

        TableHelpers::ConfigSecrets configSecrets(databaseHelper);
        std::string raw1 = configSecrets.LookupSecret(transaction, "k1");
        std::string raw2 = configSecrets.LookupSecret(transaction, "k2");
        EXPECT_NE(raw1, raw2)
            << "same plaintext must encrypt differently across writes";

        // Both still decrypt back to the same plaintext.
        EXPECT_EQ(secretsHelper->LookupSecret(transaction, "k1"),
                  "duplicate-value");
        EXPECT_EQ(secretsHelper->LookupSecret(transaction, "k2"),
                  "duplicate-value");
    });
}

} // namespace {
} // namespace Secrets {