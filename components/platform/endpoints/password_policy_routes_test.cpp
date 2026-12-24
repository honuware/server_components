#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/people.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/auth_helper.h"
#include "sql_util/table_helpers/password_reset_tokens.h"
#include "sql_util/table_helpers/people.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

// The password rules' defaults, seen from outside: every route that sets a
// password a person chose refuses a short one, and signing in never does. It names
// the settings as an app's test helper does, by their text.

namespace Endpoints {
namespace {

crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, Json::JsonObject body) {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = url;
    req.body = Json::Value(std::move(body)).ToString();
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

// The real length, without the leak check, which would need a stand-in.
void UseTheRealLength(EndpointTestHelper& endpointHelper) {
    endpointHelper.GetSecretsHelper()->AddSecretTest("auth_password_min_length", "15");
    endpointHelper.GetSecretsHelper()->AddSecretTest("auth_password_check_leaked", "false");
}

TEST(PasswordPolicyRoutesTest, AOneCharacterPasswordIsRefusedAtSignUp) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PolicyRegister", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        UseTheRealLength(endpointHelper);
        EXPECT_EQ(Post(endpointHelper, "/api/register", {
            { "first_name", "Olive" }, { "last_name", "Smith" },
            { "email", "new@example.com" }, { "password", "p" } }).code, 400);
    });
}

TEST(PasswordPolicyRoutesTest, AOneCharacterPasswordIsRefusedFromAResetLink) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PolicyReset", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        UseTheRealLength(endpointHelper);
        Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{ "old@example.com", "Olive", "Smith" }, "pass");
        const int64_t personId = std::stoll(TableHelpers::People(testDb.GetDatabaseHelper())
            .LookupPersonByEmail(transaction, "old@example.com")
            .at(std::string(DbSchema::kPeopleId)));
        Auth::AuthHelper auth;
        const Blob secret = auth.RandomBytes(32);
        TableHelpers::PasswordResetTokens(testDb.GetDatabaseHelper()).ReplaceForPerson(
            transaction, personId, auth.HashBinary(secret),
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"))
                + 60LL * 1000000LL);

        const auto resetTo = [&](const std::string& password) {
            return Post(endpointHelper, "/api/reset_password", {
                { "email", "old@example.com" }, { "secret", auth.Base64Encode(secret) },
                { "new_password", password } }).code;
        };
        EXPECT_EQ(resetTo("p"), 400);
        EXPECT_EQ(resetTo("violet harbour kettle"), 200) << "the link was good all along";
    });
}

TEST(PasswordPolicyRoutesTest, AnOldShortPasswordSignsInAndCantBeChangedToAOneCharacterOne) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PolicyLoginAndChange", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        UseTheRealLength(endpointHelper);
        // Signing in needs it.
        endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kWebsiteAddress, "example.test");
        Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{ "old@example.com", "Olive", "Smith" }, "pass");

        EXPECT_EQ(Post(endpointHelper, "/api/login", {
            { "email", "old@example.com" }, { "password", "pass" },
            { "remember", false } }).code, 200);
        // The sign-in's cookie is in the test browser now.
        EXPECT_EQ(Post(endpointHelper, "/api/update_user_password", {
            { "old_password", "pass" }, { "new_password", "p" } }).code, 400);
        EXPECT_TRUE(Auth::PersonHelper(testDb.GetDatabaseHelper()).VerifyPassword(
            transaction, "old@example.com", "pass"));
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
