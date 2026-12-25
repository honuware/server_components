#include "business_logic/console/support_rules.h"

#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Console {
namespace {

TEST(SupportRulesTest, NoWriteToRolesSignInsSettingsOrTheRecord) {
    const Json::Value row = Json::Value::FromText(R"({"a":"b"})");
    for (const char* table : {"roles", "role_assignments", "permissions", "role_permissions",
             "permission_implications", "admin_table_permissions", "sessions", "device_tokens",
             "password_reset_tokens", "email_verifications", "person_external_logins",
             "external_login_codes", "login_attempts", "config_secrets", "auth_events"}) {
        EXPECT_FALSE(SupportMayWrite(table, true, &row)) << table;
        EXPECT_FALSE(SupportMayWrite(table, false, &row)) << table;
    }
    EXPECT_TRUE(SupportMayWrite("bookings", true, &row));
    EXPECT_TRUE(SupportMayWrite("bookings", false, nullptr));
}

TEST(SupportRulesTest, OnPeopleOnlyTheirNamesChange) {
    const auto may = [](const char* json, bool isUpdate = true) {
        const Json::Value row = Json::Value::FromText(json);
        return SupportMayWrite("people", isUpdate, &row);
    };
    EXPECT_TRUE(may(R"({"first_name":"A","last_name":"B"})"));
    EXPECT_FALSE(may(R"({"first_name":"A"})", false));
    for (const char* column : {"password_hash", "email", "must_change_password", "locked_until"}) {
        EXPECT_FALSE(may((std::string(R"({"first_name":"A",")") + column + R"(":"x"})").c_str()))
            << column;
    }
    EXPECT_FALSE(SupportMayWrite("people", true, nullptr));
}

TEST(SupportRulesTest, KnowsAPaymentSetting) {
    for (const char* name : {"payment_processor", "payment_mode", "square_access_token",
             "payment_square_location", "stripe_secret_key", "paypal_client_secret",
             "authorize_net_transaction_key"}) {
        EXPECT_TRUE(IsPaymentKeySetting(name)) << name;
    }
    EXPECT_FALSE(IsPaymentKeySetting("mail_sender_name"));
}

TEST(SupportRulesTest, OnlySupportIsStoppedFromSavingAPaymentKey) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SupportPaymentKeys", [&](Transaction& transaction) {
        const DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t support = TableHelpers::People(db).EnsureSupportPerson(transaction);
        const int64_t owner = testDb.AddPerson(transaction, "own@example.com", "O", "W", "h");
        const auto inner = Secrets::Test::MakeTestSecretsHelper();

        const auto asSupport = GuardPaymentKeys(inner, db, support);
        EXPECT_THROW(
            asSupport->AddSecret(transaction, "stripe_secret_key", "x"), SupportCannotChange);
        asSupport->AddSecret(transaction, "studio_colour", "blue");
        EXPECT_EQ(asSupport->LookupSecret(transaction, "studio_colour"), "blue");

        const auto asOwner = GuardPaymentKeys(inner, db, owner);
        asOwner->AddSecret(transaction, "stripe_secret_key", "mine");
        EXPECT_EQ(inner->LookupSecret(transaction, "stripe_secret_key"), "mine");
        EXPECT_EQ(asOwner->LookupSecrets(transaction, {"studio_colour"}).at("studio_colour"),
            "blue");
        EXPECT_EQ(GuardPaymentKeys(nullptr, db, owner), nullptr);
    });
}

}  // namespace
}  // namespace Console
