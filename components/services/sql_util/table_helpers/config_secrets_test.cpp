#include "config_secrets.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "sql_util/database_common.h"
#include "util/file_util.h"
#include "test/src/util/counting_transaction.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/table_matcher.h"
#include "util/secrets/site_settings_generation.h"

namespace TableHelpers {
namespace {

using ::testing::UnorderedElementsAre;

TEST(ConfigSecretsTest, AddSecretBasic)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.AddSecretBasic", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        ConfigSecrets configSecrets(databaseHelper);
        configSecrets.AddSecret(transaction, "test1", "value1");
        configSecrets.AddSecret(transaction, "test2", "value2");

        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test1"), "value1");
        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test2"), "value2");
        });
}

TEST(ConfigSecretsTest, AddSecretDuplicate)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.AddSecretDuplicate", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        ConfigSecrets configSecrets(databaseHelper);
        configSecrets.AddSecret(transaction, "test1", "value1");
        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test1"), "value1");
        configSecrets.AddSecret(transaction, "test1", "value2");
        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test1"), "value2");
        });
}

TEST(ConfigSecretsTest, LookupSecretNotFound)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.LookupSecretNotFound", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();

        ConfigSecrets configSecrets(databaseHelper);
        ASSERT_EQ(configSecrets.LookupSecret(transaction, "test1"), std::string());
        });
}

// Beta feedback 9.2 — every name in one query.
TEST(ConfigSecretsTest, LookupSecretsReadsEveryNameInOneQuery)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.LookupSecrets", [&](Transaction& transaction) {
        ConfigSecrets configSecrets(testDatabaseUtil.GetDatabaseHelper());
        configSecrets.AddSecret(transaction, "lookup_many_a", "value a");
        configSecrets.AddSecret(transaction, "lookup_many_b", "it's \"quoted\", with, commas");
        configSecrets.AddSecret(transaction, "lookup_many_unasked", "not asked for");

        CountingTransaction counting(transaction);
        KeyValueTable values = configSecrets.LookupSecrets(
            counting, {"lookup_many_a", "lookup_many_b", "lookup_many_missing"});
        EXPECT_EQ(counting.GetStatementCount(), 1);
        EXPECT_EQ(values.size(), 3u);
        EXPECT_EQ(values.at("lookup_many_a"), "value a");
        EXPECT_EQ(values.at("lookup_many_b"), "it's \"quoted\", with, commas");
        // A name with no row is answered "", as LookupSecret does.
        EXPECT_EQ(values.at("lookup_many_missing"), "");
        EXPECT_EQ(values.count("lookup_many_unasked"), 0u);
        });
}

TEST(ConfigSecretsTest, LookupStoredSecretsTellsAMissingNameFromAnEmptyValue)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.LookupStored", [&](Transaction& transaction) {
        ConfigSecrets configSecrets(testDatabaseUtil.GetDatabaseHelper());
        configSecrets.AddSecret(transaction, "lookup_stored_a", "value a");
        configSecrets.AddSecret(transaction, "lookup_stored_empty", "");

        CountingTransaction counting(transaction);
        KeyValueTable values = configSecrets.LookupStoredSecrets(
            counting, {"lookup_stored_a", "lookup_stored_empty", "lookup_stored_missing", "two\nlines"});
        EXPECT_EQ(counting.GetStatementCount(), 1);
        EXPECT_EQ(values.size(), 2u);
        EXPECT_EQ(values.at("lookup_stored_a"), "value a");
        EXPECT_EQ(values.at("lookup_stored_empty"), "");
        });
}

TEST(ConfigSecretsTest, LookupSecretsWithNoNamesRunsNothing)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.LookupSecretsNone", [&](Transaction& transaction) {
        ConfigSecrets configSecrets(testDatabaseUtil.GetDatabaseHelper());
        CountingTransaction counting(transaction);
        EXPECT_TRUE(configSecrets.LookupSecrets(counting, {}).empty());
        // A name holding the separator is never looked up.
        KeyValueTable odd = configSecrets.LookupSecrets(counting, {"two\nlines"});
        EXPECT_EQ(odd.at("two\nlines"), "");
        EXPECT_EQ(counting.GetStatementCount(), 0);
        });
}

TEST(ConfigSecretsTest, AddSecretCountsAsASiteSettingsChange)
{
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("ConfigSecretsTest.AddSecretGeneration", [&](Transaction& transaction) {
        ConfigSecrets configSecrets(testDatabaseUtil.GetDatabaseHelper());
        std::uint64_t before = Secrets::SiteSettingsGeneration();
        configSecrets.AddSecret(transaction, "generation_probe", "1");
        EXPECT_GT(Secrets::SiteSettingsGeneration(), before);
        });
}

} // namespace {
} // namespace TableHelpers {