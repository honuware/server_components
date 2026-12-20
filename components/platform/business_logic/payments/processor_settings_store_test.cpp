#include "business_logic/payments/processor_settings_store.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <memory>
#include <stdexcept>
#include <tuple>
#include <vector>

#include "test/src/util/database_test_helper.h"
#include "util/secrets/secrets_at_rest.h"
#include "sql_util/table_helpers/config_secrets.h"

namespace Payments {
namespace {

const ProcessorMode kStripeTest{Processor::Stripe, Mode::Test};
const ProcessorMode kStripeLive{Processor::Stripe, Mode::Live};
const ProcessorMode kPayPalTest{Processor::PayPal, Mode::Test};
const ProcessorMode kAuthorizeNetTest{Processor::AuthorizeNet, Mode::Test};
const ProcessorMode kAuthorizeNetLive{Processor::AuthorizeNet, Mode::Live};
const ProcessorMode kSquareTest{Processor::Square, Mode::Test};
const ProcessorMode kSquareLive{Processor::Square, Mode::Live};

constexpr int64_t kNow = 1'800'000'000'000'000;

Secrets::SecretsAtRestPtr MakeAtRest() {
    Blob key(crypto_secretbox_KEYBYTES, std::byte{0x42});
    return std::make_shared<Secrets::SecretsAtRest>(key);
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

void SaveAllStripeKeys(ProcessorSettings& settings, Transaction& transaction, const ProcessorMode& mode) {
    const std::string kind = std::string(ModeName(mode.mode));
    settings.SetKey(transaction, mode, KeyField::StripePublishableKey, "pk_" + kind + "_PUBLISHABLE", kNow);
    settings.SetKey(transaction, mode, KeyField::StripeSecretKey, "sk_" + kind + "_SECRETVALUE1234", kNow);
    settings.SetKey(transaction, mode, KeyField::StripeWebhookSecret, "whsec_WEBHOOKVALUE5678", kNow);
}

void SaveAllPayPalKeys(ProcessorSettings& settings, Transaction& transaction) {
    settings.SetKey(transaction, kPayPalTest, KeyField::PayPalClientId, "AYCLIENTIDPUBLIC", kNow);
    settings.SetKey(transaction, kPayPalTest, KeyField::PayPalClientSecret, "EPAYPALSECRETVALUE", kNow);
    settings.SetKey(transaction, kPayPalTest, KeyField::PayPalWebhookId, "WEBHOOKIDVALUE99", kNow);
}

void SaveAllAuthorizeNetKeys(ProcessorSettings& settings, Transaction& transaction, const ProcessorMode& mode) {
    settings.SetKey(transaction, mode, KeyField::AuthorizeNetApiLoginId, "LOGINIDPUBLIC", kNow);
    settings.SetKey(transaction, mode, KeyField::AuthorizeNetTransactionKey, "TXKEYSECRETVALUE", kNow);
    settings.SetKey(transaction, mode, KeyField::AuthorizeNetClientKey, "CLIENTKEYPUBLIC", kNow);
    settings.SetKey(transaction, mode, KeyField::AuthorizeNetSignatureKey, "ABCDEF0123456789", kNow);
}

TEST(ProcessorSettingsStoreTest, ANewStudioIsOnSquareInTestMode) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.ANewStudioIsOnSquareInTestMode",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            EXPECT_EQ(settings.GetCurrent(transaction), kSquareTest);
        });
}

TEST(ProcessorSettingsStoreTest, KeysRoundTripAndAreEncryptedOnDisk) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.KeysRoundTripAndAreEncryptedOnDisk",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
            ProcessorSettings settings(Secrets::MakeSecretsHelper(databaseHelper, MakeAtRest()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);

            ProcessorKeys keys = settings.GetKeys(transaction, kStripeTest);
            EXPECT_EQ(keys[KeyField::StripeSecretKey], "sk_test_SECRETVALUE1234");
            EXPECT_EQ(keys[KeyField::StripePublishableKey], "pk_test_PUBLISHABLE");

            // The row itself holds ciphertext, not the secret.
            TableHelpers::ConfigSecrets configSecrets(databaseHelper);
            std::string raw = configSecrets.LookupSecret(
                transaction, KeySecretName(kStripeTest, KeyField::StripeSecretKey));
            EXPECT_TRUE(Secrets::SecretsAtRest::IsEncrypted(raw));
            EXPECT_FALSE(Contains(raw, "SECRETVALUE1234"));
        });
}

TEST(ProcessorSettingsStoreTest, EachPairKeepsItsOwnKeys) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.EachPairKeepsItsOwnKeys",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);
            EXPECT_TRUE(settings.GetKeys(transaction, kStripeLive).empty());
            EXPECT_TRUE(settings.GetKeys(transaction, kSquareTest).empty());
        });
}

TEST(ProcessorSettingsStoreTest, ASecretIsNeverInTheKeyStatuses) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.ASecretIsNeverInTheKeyStatuses",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);

            std::vector<KeyStatus> statuses = settings.GetKeyStatuses(transaction, kStripeTest);
            ASSERT_EQ(statuses.size(), 3u);

            EXPECT_EQ(statuses[0].field, KeyField::StripePublishableKey);
            EXPECT_EQ(statuses[0].publicValue, "pk_test_PUBLISHABLE");
            EXPECT_TRUE(statuses[0].lastFour.empty());

            EXPECT_EQ(statuses[1].field, KeyField::StripeSecretKey);
            EXPECT_TRUE(statuses[1].isSet);
            EXPECT_TRUE(statuses[1].publicValue.empty());
            EXPECT_EQ(statuses[1].lastFour, "1234");
            EXPECT_EQ(statuses[1].savedAtMicros, kNow);

            EXPECT_EQ(statuses[2].lastFour, "5678");
            EXPECT_TRUE(statuses[2].publicValue.empty());
        });
}

TEST(ProcessorSettingsStoreTest, UnsetBoxesShowAsUnset) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.UnsetBoxesShowAsUnset",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            for (const KeyStatus& status : settings.GetKeyStatuses(transaction, kSquareLive)) {
                EXPECT_FALSE(status.isSet);
                EXPECT_EQ(status.savedAtMicros, 0);
            }
        });
}

TEST(ProcessorSettingsStoreTest, SetKeyRefusesWhatTheWrongBoxWouldTake) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.SetKeyRefusesWhatTheWrongBoxWouldTake",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            EXPECT_THROW(settings.SetKey(transaction, kStripeTest, KeyField::StripeSecretKey, "", kNow),
                std::invalid_argument);
            EXPECT_THROW(settings.SetKey(transaction, kStripeTest, KeyField::StripeSecretKey, "sk_live_abc", kNow),
                std::invalid_argument);
            EXPECT_THROW(settings.SetKey(transaction, kStripeTest, KeyField::StripeSecretKey, "pk_test_abc", kNow),
                std::invalid_argument);
            // A Square box under Stripe's pair.
            EXPECT_THROW(settings.SetKey(transaction, kStripeTest, KeyField::SquareAccessToken, "EAAA", kNow),
                std::invalid_argument);
            EXPECT_TRUE(settings.GetKeys(transaction, kStripeTest).empty());
        });
}

TEST(ProcessorSettingsStoreTest, ASwitchNeedsEveryKeyOfTheTarget) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.ASwitchNeedsEveryKeyOfTheTarget",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            settings.SetKey(transaction, kStripeTest, KeyField::StripeSecretKey, "sk_test_SECRETVALUE1234", kNow);
            settings.RecordConnectionPassed(transaction, kStripeTest);

            EXPECT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::KeysIncomplete);
            EXPECT_EQ(settings.GetCurrent(transaction), kSquareTest);
        });
}

// Phase 26.3: a studio missing a key can't switch to that processor.
TEST(ProcessorSettingsStoreTest, AStudioMissingAPayPalKeyCannotSwitchToPayPal) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.AStudioMissingAPayPalKeyCannotSwitchToPayPal",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            // Everything but the webhook ID.
            settings.SetKey(transaction, kPayPalTest, KeyField::PayPalClientId, "AYCLIENTIDPUBLIC", kNow);
            settings.SetKey(transaction, kPayPalTest, KeyField::PayPalClientSecret, "EPAYPALSECRETVALUE", kNow);
            settings.RecordConnectionPassed(transaction, kPayPalTest);

            EXPECT_EQ(settings.SwitchTo(transaction, kPayPalTest), SwitchResult::KeysIncomplete);
            EXPECT_EQ(settings.GetCurrent(transaction), kSquareTest);

            settings.SetKey(transaction, kPayPalTest, KeyField::PayPalWebhookId, "WEBHOOKIDVALUE99", kNow);
            settings.RecordConnectionPassed(transaction, kPayPalTest);
            EXPECT_EQ(settings.SwitchTo(transaction, kPayPalTest), SwitchResult::Switched);
            EXPECT_EQ(settings.GetCurrent(transaction), kPayPalTest);
        });
}

TEST(ProcessorSettingsStoreTest, AStudioMissingAnAuthorizeNetKeyCannotSwitchToAuthorizeNet) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "ProcessorSettingsStoreTest.AStudioMissingAnAuthorizeNetKeyCannotSwitchToAuthorizeNet",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            // Everything but the signature key.
            settings.SetKey(transaction, kAuthorizeNetTest, KeyField::AuthorizeNetApiLoginId, "LOGINIDPUBLIC", kNow);
            settings.SetKey(transaction, kAuthorizeNetTest, KeyField::AuthorizeNetTransactionKey, "TXKEYSECRETVALUE", kNow);
            settings.SetKey(transaction, kAuthorizeNetTest, KeyField::AuthorizeNetClientKey, "CLIENTKEYPUBLIC", kNow);
            settings.RecordConnectionPassed(transaction, kAuthorizeNetTest);

            EXPECT_EQ(settings.SwitchTo(transaction, kAuthorizeNetTest), SwitchResult::KeysIncomplete);
            EXPECT_EQ(settings.GetCurrent(transaction), kSquareTest);
        });
}

TEST(ProcessorSettingsStoreTest, PayPalAndAuthorizeNetSwitchOnlyAfterTestConnectionPasses) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "ProcessorSettingsStoreTest.PayPalAndAuthorizeNetSwitchOnlyAfterTestConnectionPasses",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllPayPalKeys(settings, transaction);
            SaveAllAuthorizeNetKeys(settings, transaction, kAuthorizeNetTest);
            SaveAllAuthorizeNetKeys(settings, transaction, kAuthorizeNetLive);

            EXPECT_EQ(settings.SwitchTo(transaction, kPayPalTest), SwitchResult::ConnectionNotTested);
            EXPECT_EQ(settings.SwitchTo(transaction, kAuthorizeNetTest), SwitchResult::ConnectionNotTested);

            // A pass for the sandbox is not a pass for live.
            settings.RecordConnectionPassed(transaction, kAuthorizeNetTest);
            EXPECT_EQ(settings.SwitchTo(transaction, kAuthorizeNetLive), SwitchResult::ConnectionNotTested);
            EXPECT_EQ(settings.SwitchTo(transaction, kAuthorizeNetTest), SwitchResult::Switched);

            // A key changed after the test: only a pass recorded for the new keys counts.
            settings.SetKey(transaction, kAuthorizeNetTest, KeyField::AuthorizeNetTransactionKey, "ANOTHERTXKEY0001", kNow + 1);
            EXPECT_EQ(settings.SwitchTo(transaction, kPayPalTest), SwitchResult::ConnectionNotTested);
            settings.RecordConnectionPassed(transaction, kPayPalTest);
            EXPECT_EQ(settings.SwitchTo(transaction, kPayPalTest), SwitchResult::Switched);
        });
}

TEST(ProcessorSettingsStoreTest, PayPalAndAuthorizeNetSecretsAreEncryptedAndNeverShownWhole) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "ProcessorSettingsStoreTest.PayPalAndAuthorizeNetSecretsAreEncryptedAndNeverShownWhole",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
            ProcessorSettings settings(Secrets::MakeSecretsHelper(databaseHelper, MakeAtRest()));
            SaveAllPayPalKeys(settings, transaction);
            SaveAllAuthorizeNetKeys(settings, transaction, kAuthorizeNetTest);

            ProcessorKeys payPal = settings.GetKeys(transaction, kPayPalTest);
            EXPECT_EQ(payPal[KeyField::PayPalClientSecret], "EPAYPALSECRETVALUE");
            EXPECT_EQ(payPal[KeyField::PayPalClientId], "AYCLIENTIDPUBLIC");
            ProcessorKeys authorizeNet = settings.GetKeys(transaction, kAuthorizeNetTest);
            EXPECT_EQ(authorizeNet[KeyField::AuthorizeNetTransactionKey], "TXKEYSECRETVALUE");
            EXPECT_EQ(authorizeNet[KeyField::AuthorizeNetSignatureKey], "ABCDEF0123456789");

            // What the page shows back: the last four of a secret, never the whole.
            for (const KeyStatus& status : settings.GetKeyStatuses(transaction, kPayPalTest)) {
                EXPECT_TRUE(status.isSet);
                if (status.field == KeyField::PayPalClientSecret || status.field == KeyField::PayPalWebhookId) {
                    EXPECT_TRUE(status.publicValue.empty());
                    EXPECT_EQ(status.lastFour.size(), 4u);
                } else {
                    EXPECT_EQ(status.publicValue, "AYCLIENTIDPUBLIC");
                }
            }
            for (const KeyStatus& status : settings.GetKeyStatuses(transaction, kAuthorizeNetTest)) {
                if (status.field == KeyField::AuthorizeNetTransactionKey ||
                    status.field == KeyField::AuthorizeNetSignatureKey) {
                    EXPECT_TRUE(status.publicValue.empty());
                    EXPECT_FALSE(Contains(status.lastFour, "SECRET"));
                }
            }

            // The rows hold ciphertext, not the secrets.
            TableHelpers::ConfigSecrets configSecrets(databaseHelper);
            for (const auto& [pair, field, plain] : std::vector<std::tuple<ProcessorMode, KeyField, std::string>>{
                     {kPayPalTest, KeyField::PayPalClientSecret, "PAYPALSECRETVALUE"},
                     {kAuthorizeNetTest, KeyField::AuthorizeNetTransactionKey, "TXKEYSECRETVALUE"},
                     {kAuthorizeNetTest, KeyField::AuthorizeNetSignatureKey, "ABCDEF0123456789"}}) {
                std::string raw = configSecrets.LookupSecret(transaction, KeySecretName(pair, field));
                EXPECT_TRUE(Secrets::SecretsAtRest::IsEncrypted(raw));
                EXPECT_FALSE(Contains(raw, plain));
            }
        });
}

TEST(ProcessorSettingsStoreTest, AnAuthorizeNetSignatureKeyThatIsNotHexIsRefused) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction(
        "ProcessorSettingsStoreTest.AnAuthorizeNetSignatureKeyThatIsNotHexIsRefused",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            EXPECT_THROW(
                settings.SetKey(transaction, kAuthorizeNetTest, KeyField::AuthorizeNetSignatureKey, "not hex", kNow),
                std::invalid_argument);
            EXPECT_THROW(
                settings.SetKey(transaction, kPayPalTest, KeyField::PayPalClientSecret, "has a space", kNow),
                std::invalid_argument);
            EXPECT_TRUE(settings.GetKeys(transaction, kAuthorizeNetTest).empty());
        });
}

TEST(ProcessorSettingsStoreTest, ASwitchIsRefusedUntilTestConnectionPasses) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.ASwitchIsRefusedUntilTestConnectionPasses",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);

            EXPECT_FALSE(settings.HasPassedConnectionTest(transaction, kStripeTest));
            EXPECT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::ConnectionNotTested);
            EXPECT_EQ(settings.GetCurrent(transaction), kSquareTest);

            settings.RecordConnectionPassed(transaction, kStripeTest);
            EXPECT_TRUE(settings.HasPassedConnectionTest(transaction, kStripeTest));
            EXPECT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::Switched);
            EXPECT_EQ(settings.GetCurrent(transaction), kStripeTest);
            EXPECT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::AlreadyCurrent);
        });
}

TEST(ProcessorSettingsStoreTest, ChangingAKeyAfterTheTestMeansTestingAgain) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.ChangingAKeyAfterTheTestMeansTestingAgain",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);
            settings.RecordConnectionPassed(transaction, kStripeTest);
            ASSERT_TRUE(settings.HasPassedConnectionTest(transaction, kStripeTest));

            settings.SetKey(transaction, kStripeTest, KeyField::StripeSecretKey, "sk_test_ANOTHERKEY9999", kNow + 1);

            EXPECT_FALSE(settings.HasPassedConnectionTest(transaction, kStripeTest));
            EXPECT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::ConnectionNotTested);
        });
}

TEST(ProcessorSettingsStoreTest, APassForOnePairDoesNotCountForAnother) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.APassForOnePairDoesNotCountForAnother",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);
            SaveAllStripeKeys(settings, transaction, kStripeLive);
            settings.RecordConnectionPassed(transaction, kStripeTest);

            EXPECT_EQ(settings.SwitchTo(transaction, kStripeLive), SwitchResult::ConnectionNotTested);
            EXPECT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::Switched);
        });
}

TEST(ProcessorSettingsStoreTest, TheModeSwitchesWithTheProcessorKept) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.TheModeSwitchesWithTheProcessorKept",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);
            SaveAllStripeKeys(settings, transaction, kStripeLive);
            settings.RecordConnectionPassed(transaction, kStripeTest);
            settings.RecordConnectionPassed(transaction, kStripeLive);
            ASSERT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::Switched);
            ASSERT_EQ(settings.SwitchTo(transaction, kStripeLive), SwitchResult::Switched);
            EXPECT_EQ(settings.GetCurrent(transaction), kStripeLive);
        });
}

TEST(ProcessorSettingsStoreTest, ThePublicConfigFollowsTheSwitchAndHasNoSecret) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.ThePublicConfigFollowsTheSwitchAndHasNoSecret",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);

            // Still on Square: the Stripe keys are not what the page is told.
            std::string before = settings.GetPublicConfig(transaction).ToString();
            EXPECT_TRUE(Contains(before, "\"square\""));
            EXPECT_FALSE(Contains(before, "pk_test_PUBLISHABLE"));

            settings.RecordConnectionPassed(transaction, kStripeTest);
            ASSERT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::Switched);

            std::string after = settings.GetPublicConfig(transaction).ToString();
            EXPECT_TRUE(Contains(after, "\"stripe\""));
            EXPECT_TRUE(Contains(after, "pk_test_PUBLISHABLE"));
            EXPECT_FALSE(Contains(after, "SECRETVALUE1234"));
            EXPECT_FALSE(Contains(after, "WEBHOOKVALUE5678"));
        });
}

TEST(ProcessorSettingsStoreTest, KeysInUseByRenewingMembersAreNotRemoved) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.KeysInUseByRenewingMembersAreNotRemoved",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeLive);

            EXPECT_EQ(settings.RemoveKeys(transaction, kStripeLive, 3), RemoveResult::StillInUse);
            EXPECT_EQ(settings.GetKeys(transaction, kStripeLive).size(), 3u);

            EXPECT_EQ(settings.RemoveKeys(transaction, kStripeLive, 0), RemoveResult::Removed);
            EXPECT_TRUE(settings.GetKeys(transaction, kStripeLive).empty());
            EXPECT_FALSE(settings.HasPassedConnectionTest(transaction, kStripeLive));
        });
}

TEST(ProcessorSettingsStoreTest, TheKeysInUseNowAreNeverRemoved) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ProcessorSettingsStoreTest.TheKeysInUseNowAreNeverRemoved",
        [&](Transaction& transaction) {
            ProcessorSettings settings(Secrets::MakeSecretsHelper(testDatabaseUtil.GetDatabaseHelper()));
            SaveAllStripeKeys(settings, transaction, kStripeTest);
            settings.RecordConnectionPassed(transaction, kStripeTest);
            ASSERT_EQ(settings.SwitchTo(transaction, kStripeTest), SwitchResult::Switched);

            EXPECT_THROW(settings.RemoveKeys(transaction, kStripeTest, 0), std::invalid_argument);
            EXPECT_EQ(settings.GetKeys(transaction, kStripeTest).size(), 3u);
        });
}

}  // namespace
}  // namespace Payments
