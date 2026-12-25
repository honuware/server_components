#include "update_user_password.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "endpoints/endpoint_test_helper.h"
#include "endpoints/password_rules_test_util.h"
#include "endpoints/web_app.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/session.h"
#include "db_schema/auth_events.h"
#include "db_schema/login_attempts.h"
#include "db_schema/people.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "sql_util/table_helpers/auth_events.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "sql_util/table_helpers/people.h"
#include "util/secrets/secret_keys.h"
#include "util/types.h"
#include "test/src/util/database_test_helper.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"
#include "endpoints/console_test_helper.h"

namespace Endpoints {
namespace {

TEST(UpdateUserPasswordTest, UpdateUserPasswordBasic) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordBasic", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
            std::to_string(15LL * 60LL * 1000000LL)); // 15 minutes

        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());

        // Create user with known password
        Auth::PersonInfo info{ "pw_user@example.com", "First", "Last" };
        personHelper.CreateFullyValidatedUser(transaction, info, "OldPassword!");

        // Create a session token and seed cookie
        std::string sessionToken;
        ASSERT_TRUE(personHelper.CreateSessionToken(transaction, secrets, info.email, sessionToken));
        ASSERT_FALSE(sessionToken.empty());

        auto cookieMgr = endpointHelper.GetCookieManagerTest();
        Auth::CookieProperties cp;
        cp.path = "/";
        cp.sameSite = Auth::CookieSameSitePolicy::None;
        cookieMgr->SetCookie("session_token", sessionToken, cp);

        // Call endpoint: change password
        Json::JsonObject body;
        body["old_password"] = "OldPassword!";
        body["new_password"] = "NewPassword!";

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/update_user_password";
        req.body = Json::Value(std::move(body)).ToString();

        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 200);

        // Verify DB state: old password fails; new password succeeds.
        EXPECT_FALSE(personHelper.VerifyPassword(transaction, info.email, "OldPassword!"));
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, info.email, "NewPassword!"));
    });

    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, UpdateUserPasswordNoUser) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordNoUser", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        // No session cookie

        Json::JsonObject body;
        body["old_password"] = "OldPassword!";
        body["new_password"] = "NewPassword!";

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/update_user_password";
        req.body = Json::Value(std::move(body)).ToString();

        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 401);

        // Verify JSON error response format
        Json::Value respBody = Json::Value::FromText(resp.body);
        EXPECT_EQ(respBody["type"].Get<std::string>(), ErrorCodes::kNotAuthenticated);
        EXPECT_EQ(respBody["status"].Get<int64_t>(), 401);
    });

    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, ClearsMustChangePasswordFlag) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ClearsMustChangePasswordFlag", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
            std::to_string(15LL * 60LL * 1000000LL));

        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        Auth::PersonInfo info{ "clearflag@example.com", "Clear", "Flag" };
        personHelper.CreateFullyValidatedUser(transaction, info, "OldPassword1!");

        // Set must_change_password = true
        TableHelpers::People peopleTH(testDb.GetDatabaseHelper());
        KeyValueTable person = peopleTH.LookupPersonByEmail(transaction, info.email);
        int64_t personId = std::stoll(person.at(std::string(DbSchema::kPeopleId)));
        KeyValueTable updates = {
            { std::string(DbSchema::kPeopleMustChangePassword), "true" }
        };
        DbCrud::UpdateRow(
            transaction, testDb.GetDatabaseHelper(),
            DbSchema::kPeopleTable, DbSchema::kPeopleId,
            StringFromInt(personId), updates);

        // Verify the flag is set
        KeyValueTable beforeRow = peopleTH.GetPersonById(transaction, personId);
        EXPECT_EQ(beforeRow[std::string(DbSchema::kPeopleMustChangePassword)], "t");

        // Create session
        std::string sessionToken;
        ASSERT_TRUE(personHelper.CreateSessionToken(transaction, secrets, info.email, sessionToken));
        auto cookieMgr = endpointHelper.GetCookieManagerTest();
        Auth::CookieProperties cp;
        cp.path = "/";
        cp.sameSite = Auth::CookieSameSitePolicy::None;
        cookieMgr->SetCookie("session_token", sessionToken, cp);

        // Change password
        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/update_user_password";
        req.body = R"({"old_password": "OldPassword1!", "new_password": "NewPassword2!"})";
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 200);

        // Verify the flag is now cleared
        KeyValueTable afterRow = peopleTH.GetPersonById(transaction, personId);
        EXPECT_EQ(afterRow[std::string(DbSchema::kPeopleMustChangePassword)], "f");
    });

    Auth::ServerConfig::Shutdown();
}

// Phase 9.1 of the security review: a successful password change
// records a `password_changed` row in auth_events tied to the
// logged-in person_id. Forensic queries trigger on a flurry of
// these because that's the signature of a takeover spree.
TEST(UpdateUserPasswordTest, RecordsAuthEventOnSuccess) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordRecordsAuthEventOnSuccess",
        [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction,
            Secrets::kAuthSessionMaxDuractioninMicros,
            std::to_string(15LL * 60LL * 1000000LL));

        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        Auth::PersonInfo info{ "pw_audit@example.com", "F", "L" };
        personHelper.CreateFullyValidatedUser(
            transaction, info, "OldPassword!");

        TableHelpers::People people(testDb.GetDatabaseHelper());
        std::string personId = people.LookupPersonByEmail(transaction,
            info.email).at(std::string(DbSchema::kPeopleId));

        std::string sessionToken;
        ASSERT_TRUE(personHelper.CreateSessionToken(
            transaction, secrets, info.email, sessionToken));
        auto cookieMgr = endpointHelper.GetCookieManagerTest();
        Auth::CookieProperties cp;
        cp.path = "/";
        cp.sameSite = Auth::CookieSameSitePolicy::None;
        cookieMgr->SetCookie("session_token", sessionToken, cp);

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/update_user_password";
        req.body = R"({"old_password":"OldPassword!","new_password":"NewPassword!"})";
        req.add_header("User-Agent", "UnitTestUA/9.1");
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        ASSERT_EQ(resp.code, 200);

        KeyValueTable row = transaction.RunSqlStatementReturningOneRow(
            "SELECT kind, person_id, user_agent FROM auth_events "
            "WHERE kind = $1 ORDER BY id DESC LIMIT 1",
            std::string(DbSchema::kAuthEventsKindPasswordChanged));
        EXPECT_EQ(row.at("kind"),
            std::string(DbSchema::kAuthEventsKindPasswordChanged));
        EXPECT_EQ(row.at("person_id"), personId);
        EXPECT_EQ(row.at("user_agent"), "UnitTestUA/9.1");
    });
    Auth::ServerConfig::Shutdown();
}

// A wrong old_password attempt MUST NOT record password_changed —
// the change didn't happen. Failed password-change attempts are
// not currently part of the audit log (would be noise from
// fat-fingers); only successful changes are.
TEST(UpdateUserPasswordTest, WrongOldPasswordDoesNotRecordAuthEvent) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "UpdateUserPasswordWrongOldPasswordDoesNotRecord",
        [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction,
            Secrets::kAuthSessionMaxDuractioninMicros,
            std::to_string(15LL * 60LL * 1000000LL));

        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        Auth::PersonInfo info{ "pw_audit_wrong@example.com", "F", "L" };
        personHelper.CreateFullyValidatedUser(
            transaction, info, "OldPassword!");

        std::string sessionToken;
        ASSERT_TRUE(personHelper.CreateSessionToken(
            transaction, secrets, info.email, sessionToken));
        auto cookieMgr = endpointHelper.GetCookieManagerTest();
        Auth::CookieProperties cp;
        cp.path = "/";
        cp.sameSite = Auth::CookieSameSitePolicy::None;
        cookieMgr->SetCookie("session_token", sessionToken, cp);

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/update_user_password";
        req.body = R"({"old_password":"WrongPassword!","new_password":"NewPassword!"})";
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 401);

        std::string count = transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM auth_events WHERE kind = $1",
            std::string(DbSchema::kAuthEventsKindPasswordChanged));
        EXPECT_EQ(count, "0");
    });
    Auth::ServerConfig::Shutdown();
}

constexpr std::string_view kRight = "OldPassword!";

// Makes a verified account with the password kRight, signs it in on the test
// browser (in place of whoever was), and returns its id.
int64_t SignIn(
    Transaction& transaction, TestDatabaseUtil& testDb,
    EndpointTestHelper& endpointHelper, const std::string& email) {
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(15LL * 60LL * 1000000LL));
    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    personHelper.CreateFullyValidatedUser(
        transaction, Auth::PersonInfo{ email, "First", "Last" }, kRight);
    std::string sessionToken;
    EXPECT_TRUE(personHelper.CreateSessionToken(transaction, secrets, email, sessionToken));
    Auth::CookieProperties cp;
    cp.path = "/";
    cp.sameSite = Auth::CookieSameSitePolicy::None;
    endpointHelper.GetCookieManagerTest()->SetCookie("session_token", sessionToken, cp);
    return std::stoll(TableHelpers::People(testDb.GetDatabaseHelper())
        .LookupPersonByEmail(transaction, email).at(std::string(DbSchema::kPeopleId)));
}

crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, Json::JsonObject body,
    const std::string& ip) {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = url;
    req.body = Json::Value(std::move(body)).ToString();
    req.remote_ip_address = ip;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

crow::response ChangePassword(
    EndpointTestHelper& endpointHelper, std::string_view oldPassword,
    const std::string& ip = "10.0.0.1") {
    return Post(endpointHelper, "/api/update_user_password", Json::JsonObject{
        { "old_password", std::string(oldPassword) },
        { "new_password", std::string("NewPassword!") } }, ip);
}

std::string TypeOf(const crow::response& resp) {
    return Json::Value::FromText(resp.body)["type"].Get<std::string>();
}

int64_t CountedGuesses(Transaction& transaction, TestDatabaseUtil& testDb, int64_t personId) {
    return TableHelpers::LoginAttempts(testDb.GetDatabaseHelper()).RecentAttemptCountForEmail(
        transaction, Auth::LoginGate::AccountKey(personId),
        DbSchema::kLoginAttemptsKindCurrentPassword, 3600LL * 1000000LL);
}

TEST(UpdateUserPasswordTest, PastTheLimitOfWrongPasswordsEvenTheRightOneIsRefusedUntilTheWindowPasses) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordGuessLimit", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.KeepEachTransactionApart();
        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAuthLoginMaxFailuresPerEmailPerWindow, "3");
        secrets->AddSecret(transaction, Secrets::kAuthLoginFailureWindowInMicros, "60000000");
        const std::string email = "pw_limit@example.com";
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, email);
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());

        for (int i = 1; i <= 3; ++i) {
            crow::response wrong = ChangePassword(endpointHelper, "guess");
            EXPECT_EQ(wrong.code, 401);
            EXPECT_EQ(TypeOf(wrong), ErrorCodes::kInvalidCredentials);
            EXPECT_EQ(CountedGuesses(transaction, testDb, personId), i);
        }
        crow::response wrong = ChangePassword(endpointHelper, "guess");
        crow::response right = ChangePassword(endpointHelper, kRight);

        EXPECT_EQ(wrong.code, 429);
        EXPECT_EQ(right.code, 429);
        EXPECT_EQ(TypeOf(right), ErrorCodes::kTooManyAttempts);
        EXPECT_EQ(right.body, wrong.body) << "nothing says which one was right";
        EXPECT_EQ(CountedGuesses(transaction, testDb, personId), 3);
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, email, kRight));

        // Two minutes on, past the one-minute window.
        transaction.RunSqlStatement(
            "UPDATE login_attempts SET attempted_at = attempted_at - 120000000");
        EXPECT_EQ(ChangePassword(endpointHelper, kRight).code, 200);
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, email, "NewPassword!"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, ARightPasswordDoesNotCount) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordRightNotCounted", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthLoginMaxFailuresPerEmailPerWindow, "1");
        const int64_t personId =
            SignIn(transaction, testDb, endpointHelper, "pw_right@example.com");

        EXPECT_EQ(ChangePassword(endpointHelper, kRight).code, 200);
        EXPECT_EQ(ChangePassword(endpointHelper, "NewPassword!").code, 200);
        EXPECT_EQ(CountedGuesses(transaction, testDb, personId), 0);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, OneAccountsWrongPasswordsLeaveAnotherAccountAndSigningInAlone) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordOthersUnaffected", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAuthLoginMaxFailuresPerEmailPerWindow, "2");
        secrets->AddSecret(transaction, Secrets::kAuthAccountLockoutAfterFailures, "2");
        secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "example.test");  // sign-in needs it
        SignIn(transaction, testDb, endpointHelper, "pw_guessed@example.com");
        EXPECT_EQ(ChangePassword(endpointHelper, "guess").code, 401);
        EXPECT_EQ(ChangePassword(endpointHelper, "guess").code, 401);
        EXPECT_EQ(ChangePassword(endpointHelper, kRight).code, 429);

        // The owner, somewhere else.
        EXPECT_EQ(Post(endpointHelper, "/api/login", Json::JsonObject{
            { "email", std::string("pw_guessed@example.com") },
            { "password", std::string(kRight) },
            { "remember", false } }, "10.0.0.2").code, 200);

        SignIn(transaction, testDb, endpointHelper, "pw_other@example.com");
        EXPECT_EQ(ChangePassword(endpointHelper, kRight).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, WrongPasswordsFromOneIpCountWhicheverAccountTheyWereFor) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordGuessesPerIp", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthLoginMaxFailuresPerIpPerWindow, "1");
        SignIn(transaction, testDb, endpointHelper, "pw_first@example.com");
        EXPECT_EQ(ChangePassword(endpointHelper, "guess", "10.0.0.1").code, 401);

        // Another member, with no failures of their own.
        SignIn(transaction, testDb, endpointHelper, "pw_second@example.com");

        crow::response refused = ChangePassword(endpointHelper, kRight, "10.0.0.1");
        EXPECT_EQ(refused.code, 429);
        EXPECT_EQ(TypeOf(refused), ErrorCodes::kTooManyAttempts);
        EXPECT_EQ(ChangePassword(endpointHelper, kRight, "10.0.0.2").code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, GuessesAtTheEmailChangeCountHereToo) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordSharedCount", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthLoginMaxFailuresPerEmailPerWindow, "2");
        SignIn(transaction, testDb, endpointHelper, "pw_shared@example.com");

        EXPECT_EQ(Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("pw_moved@example.com") },
            { "current_password", std::string("guess") } }, "10.0.0.1").code, 401);
        EXPECT_EQ(ChangePassword(endpointHelper, "guess").code, 401);
        EXPECT_EQ(ChangePassword(endpointHelper, kRight).code, 429);
    });
    Auth::ServerConfig::Shutdown();
}

crow::response ChangePasswordTo(
    EndpointTestHelper& endpointHelper, std::string_view oldPassword, std::string_view newPassword) {
    return Post(endpointHelper, "/api/update_user_password", Json::JsonObject{
        { "old_password", std::string(oldPassword) },
        { "new_password", std::string(newPassword) } }, "10.0.0.1");
}

TEST(UpdateUserPasswordTest, ANewPasswordThatBreaksARuleIsRefusedOnceTheCurrentOneIsRight) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordRules", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto leaks = Endpoints::Test::UseRealPasswordRules(endpointHelper);
        leaks->leaked = { "correct horse battery staple" };
        const std::string email = "river@example.com";
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, email);
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        const auto rule = [&](std::string_view password) {
            crow::response resp = ChangePasswordTo(endpointHelper, kRight, password);
            EXPECT_EQ(resp.code, 400) << password;
            const Json::Value refusal = Json::Value::FromText(resp.body);
            EXPECT_EQ(refusal["field"].Get<std::string>(), "new_password") << password;
            return refusal["constraint"].Get<std::string>();
        };

        EXPECT_EQ(rule(""), "too_short");
        EXPECT_EQ(rule("NewPassword!"), "too_short");
        EXPECT_EQ(rule("down by the river bank"), "contains_name");
        EXPECT_EQ(rule("who was the first person"), "contains_name");
        EXPECT_EQ(rule("correct horse battery staple"), "leaked");
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, email, kRight));
        EXPECT_EQ(CountedGuesses(transaction, testDb, personId), 0);

        // With the current one wrong, nothing is said of the new one, or asked.
        const size_t asked = leaks->asked.size();
        EXPECT_EQ(ChangePasswordTo(endpointHelper, "guess", "p").code, 401);
        EXPECT_EQ(ChangePasswordTo(endpointHelper, "guess", "violet harbour kettle").code, 401);
        EXPECT_EQ(leaks->asked.size(), asked);
        EXPECT_EQ(CountedGuesses(transaction, testDb, personId), 2);

        EXPECT_EQ(ChangePasswordTo(endpointHelper, kRight, "violet harbour kettle").code, 200);
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, email, "violet harbour kettle"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(UpdateUserPasswordTest, APasswordResetDuringTheLeakCheckIsKept) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserPasswordResetMeanwhile", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto leaks = Endpoints::Test::UseRealPasswordRules(endpointHelper);
        const std::string email = "pw_meanwhile@example.com";
        SignIn(transaction, testDb, endpointHelper, email);
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        leaks->onAsked = [&]() {
            personHelper.UpdatePassword(transaction, email, "the owner's own choice");
        };

        EXPECT_EQ(ChangePasswordTo(endpointHelper, kRight, "violet harbour kettle").code, 401);
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, email, "the owner's own choice"));
    });
    Auth::ServerConfig::Shutdown();
}

// Multi-tenant Phase 12: what the platform's support may not do on a client's site.
TEST(UpdateUserPasswordTest, SupportHasNoPasswordToChange) {
    WithConsole("update_user_passwordSupport", [](ConsoleDeployment& server) {
        server.OpenAsSupport("one");
        const auto reply = server.Post("one", "update_user_password",
            R"({"old_password":"!","new_password":"Password123!",)"
            R"("current_password":"!","password":"Password123!"})");
        EXPECT_EQ(reply.code, 403) << reply.body;
        EXPECT_EQ(reply.Problem(), "support_cannot_change");
        EXPECT_EQ(server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT password_hash FROM people WHERE email LIKE 'platform-support@%'"), "!");
    });
}

} // namespace
} // namespace Endpoints