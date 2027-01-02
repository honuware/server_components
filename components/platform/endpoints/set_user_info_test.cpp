#include "set_user_info.h"

#include <map>
#include <regex>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/session.h"
#include "util/secrets/secret_keys.h"
#include "test/src/util/database_test_helper.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"
#include "util/mail/mail_helper_test_util.h"
#include "db_schema/auth_events.h"
#include "db_schema/login_attempts.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "endpoints/console_test_helper.h"

namespace Endpoints {
namespace {

// Signs `email` up with `password` and puts its session cookie on the test
// browser. Returns the person's id.
int64_t SignIn(
    Transaction& transaction, TestDatabaseUtil& testDb,
    EndpointTestHelper& endpointHelper, const Auth::PersonInfo& info,
    const std::string& password) {
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(15LL * 60LL * 1000000LL)); // 15 minutes
    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    personHelper.CreateFullyValidatedUser(transaction, info, password);
    std::string sessionToken;
    EXPECT_TRUE(personHelper.CreateSessionToken(transaction, secrets, info.email, sessionToken));
    Auth::CookieProperties cp;
    cp.path = "/";
    cp.sameSite = Auth::CookieSameSitePolicy::None;
    endpointHelper.GetCookieManagerTest()->SetCookie("session_token", sessionToken, cp);
    return std::stoll(transaction.RunSqlStatementReturningOneRow(
        "SELECT id FROM people WHERE email = $1", info.email).at("id"));
}

crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, Json::JsonObject body,
    const std::string& userAgent = "", const std::string& ip = "") {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = url;
    req.body = Json::Value(std::move(body)).ToString();
    if (!userAgent.empty()) {
        req.add_header("User-Agent", userAgent);
    }
    req.remote_ip_address = ip;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    // The confirmation mail is queued on the ThreadPool.
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

Auth::PersonInfo Lookup(Transaction& transaction, TestDatabaseUtil& testDb, int64_t personId) {
    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    Auth::PersonInfo info;
    EXPECT_TRUE(personHelper.LookupPerson(transaction, personId, info))
        << "still a verified account";
    return info;
}

std::string SecretIn(const ::Mail::MailMessage& message) {
    std::smatch match;
    const std::string body = message.GetBodyHtml();
    EXPECT_TRUE(std::regex_search(body, match, std::regex("secret=([A-Za-z0-9_-]+)")));
    return match.size() > 1 ? match[1].str() : std::string();
}

TEST(SetUserInfoTest, SetUserInfoBasicSetUserInfo) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoBasicSetUserInfo", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        // The account page sends its own address back with the names: no
        // change, and no password needed.
        crow::response resp = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("Info_User@example.com") },
            { "first_name", std::string("NewFirst") },
            { "last_name", std::string("NewLast") } });

        EXPECT_EQ(resp.code, 200);
        EXPECT_EQ(Json::Value::FromText(resp.body)["email_change"].Get<std::string>(), "none");
        Auth::PersonInfo after = Lookup(transaction, testDb, personId);
        EXPECT_EQ(after.email, "info_user@example.com");
        EXPECT_EQ(after.firstName, "NewFirst");
        EXPECT_EQ(after.lastName, "NewLast");
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());

        // An empty email, like a missing one, is no change either.
        crow::response empty = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("") },
            { "last_name", std::string("Again") } });
        EXPECT_EQ(empty.code, 200);
        EXPECT_EQ(Json::Value::FromText(empty.body)["email_change"].Get<std::string>(), "none");
        EXPECT_EQ(Lookup(transaction, testDb, personId).lastName, "Again");
        EXPECT_EQ(Lookup(transaction, testDb, personId).email, "info_user@example.com");
    });

    Auth::ServerConfig::Shutdown();
}

// Security finding S3: posting a new email used to write it straight into
// people.email, and the account stayed verified under an address its member
// need not own. Now the email is unchanged until the link mailed to the new
// address is followed.
TEST(SetUserInfoTest, ANewEmailIsUnchangedUntilTheConfirmationLinkIsUsed) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoNewEmailPending", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        crow::response resp = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("new_email@example.com") },
            { "current_password", std::string("MyPassword!") },
            { "first_name", std::string("NewFirst") } });

        EXPECT_EQ(resp.code, 200);
        EXPECT_EQ(Json::Value::FromText(resp.body)["email_change"].Get<std::string>(), "pending");
        Auth::PersonInfo pending = Lookup(transaction, testDb, personId);
        EXPECT_EQ(pending.email, "info_user@example.com") << "unchanged until confirmed";
        EXPECT_EQ(pending.firstName, "NewFirst") << "the names are saved at once";
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        EXPECT_FALSE(personHelper.IsPerson(transaction, "new_email@example.com"));
        EXPECT_EQ(std::stoll(transaction.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM auth_events WHERE kind = $1 AND person_id = $2",
                      std::string(DbSchema::kAuthEventsKindEmailChangeRequested),
                      std::to_string(personId))),
                  1);

        // The account page can show where the link went (review finding 2).
        crow::response userInfo = Post(endpointHelper, "/api/get_user_info", Json::JsonObject{});
        ASSERT_EQ(userInfo.code, 200);
        Json::Value shown = Json::Value::FromText(userInfo.body);
        EXPECT_EQ(shown["email"].Get<std::string>(), "info_user@example.com");
        EXPECT_EQ(shown["pending_email"].Get<std::string>(), "new_email@example.com");

        const auto& messages = endpointHelper.GetMailHelper()->GetMessages();
        ASSERT_EQ(messages.size(), 1u);
        EXPECT_EQ(messages[0].GetTo()[0].address, "new_email@example.com");
        const std::string secret = SecretIn(messages[0]);

        crow::response confirm = Post(endpointHelper, "/api/confirm_email_change", Json::JsonObject{
            { "email", std::string("info_user@example.com") },
            { "new_email", std::string("new_email@example.com") },
            { "secret", secret } });

        EXPECT_EQ(confirm.code, 200);
        EXPECT_EQ(Lookup(transaction, testDb, personId).email, "new_email@example.com");
        crow::response after = Post(endpointHelper, "/api/get_user_info", Json::JsonObject{});
        ASSERT_EQ(after.code, 200);
        EXPECT_EQ(Json::Value::FromText(after.body)["pending_email"].Get<std::string>(), "");
    });

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, ANewEmailWithoutTheRightCurrentPasswordIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoNewEmailNeedsPassword", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        crow::response missing = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("someone_else@gmail.com") },
            { "first_name", std::string("Renamed") } });
        crow::response wrong = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("someone_else@gmail.com") },
            { "current_password", std::string("not-my-password") },
            { "first_name", std::string("Renamed") } });

        EXPECT_EQ(missing.code, 401);
        EXPECT_EQ(wrong.code, 401);
        EXPECT_EQ(Json::Value::FromText(wrong.body)["type"].Get<std::string>(),
                  ErrorCodes::kInvalidCredentials);
        Auth::PersonInfo after = Lookup(transaction, testDb, personId);
        EXPECT_EQ(after.email, "info_user@example.com");
        EXPECT_EQ(after.firstName, "First") << "a refused change changes nothing";
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM auth_events WHERE kind = $1 AND person_id = $2",
                      std::string(DbSchema::kAuthEventsKindLoginFailure),
                      std::to_string(personId)), "1")
            << "the wrong password is logged, the missing one is not";
    });

    Auth::ServerConfig::Shutdown();
}

// Asks to move the account to `newEmail`, renaming it "Renamed" with it.
crow::response AskToMove(
    EndpointTestHelper& endpointHelper, const std::string& newEmail,
    const std::string& password, const std::string& userAgent = "",
    const std::string& ip = "") {
    return Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
        { "email", newEmail },
        { "current_password", password },
        { "first_name", std::string("Renamed") } }, userAgent, ip);
}

std::string TypeOf(const crow::response& resp) {
    return Json::Value::FromText(resp.body)["type"].Get<std::string>();
}

constexpr int64_t kHourUs = 3600LL * 1000000LL;

// The whole of an answer: its status, every header and its body.
std::string WholeAnswer(const crow::response& resp) {
    std::multimap<std::string, std::string> headers(resp.headers.begin(), resp.headers.end());
    std::string text = std::to_string(resp.code) + "\n";
    for (const auto& [name, value] : headers) {
        text += name + ": " + value + "\n";
    }
    return text + "\n" + resp.body;
}

// What a member sees who asks to move to each of `addresses` in turn, and the
// account page's answer after each. With `taken`, every one of the addresses
// has an account; without, none does.
struct AskedAddresses {
    std::vector<std::string> answers;
    std::vector<int> codes;
    std::vector<std::string> subjects;
};

AskedAddresses AskForEach(
    const std::vector<std::string>& addresses, bool taken,
    std::string_view capKey, const std::string& cap) {
    AskedAddresses seen;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoTakenOrFree", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(transaction, capKey, cap);
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        for (const std::string& address : addresses) {
            if (taken && !personHelper.IsPerson(transaction, address)) {
                personHelper.CreateFullyValidatedUser(
                    transaction, Auth::PersonInfo{ address, "Bob", "Jones" }, "pw");
            }
        }
        const int64_t personId = SignIn(transaction, testDb, endpointHelper,
            Auth::PersonInfo{ "info_user@example.com", "First", "Last" }, "MyPassword!");

        for (const std::string& address : addresses) {
            const crow::response answer = AskToMove(endpointHelper, address, "MyPassword!");
            seen.codes.push_back(answer.code);
            seen.answers.push_back(WholeAnswer(answer));

            crow::response page = Post(endpointHelper, "/api/get_user_info", Json::JsonObject{});
            EXPECT_EQ(page.code, 200);
            // These two belong to the run, not to the address.
            Json::Value shown = Json::Value::FromText(page.body);
            shown.GetChildren().erase("person_id");
            shown.GetChildren().erase("created_at");
            page.body = shown.ToString();
            page.headers.erase("Content-Length");
            seen.answers.push_back(WholeAnswer(page));
        }
        EXPECT_EQ(Lookup(transaction, testDb, personId).email, "info_user@example.com");
        // The same rows are written for both, so the same work is done.
        for (const char* sql : {
                 "SELECT COUNT(*) FROM auth_events WHERE kind = 'email_change_requested'",
                 "SELECT COUNT(*) FROM login_attempts WHERE kind = 'email_change'",
                 "SELECT COUNT(*) FROM email_verifications WHERE new_email IS NOT NULL" }) {
            seen.answers.push_back(transaction.RunSqlStatementReturningOneValue(sql));
        }
        for (const auto& message : endpointHelper.GetMailHelper()->GetMessages()) {
            seen.subjects.push_back(message.GetSubject());
        }
    });
    return seen;
}

// A member could otherwise find out here who has an account.
TEST(SetUserInfoTest, AnAddressAnotherAccountHasIsAnsweredAsAFreeOneToTheAddressLimit) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    const std::vector<std::string> addresses(4, "asked@example.com");
    const AskedAddresses free = AskForEach(
        addresses, false, Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow, "2");
    const AskedAddresses taken = AskForEach(
        addresses, true, Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow, "2");

    EXPECT_EQ(free.codes, (std::vector<int>{ 200, 200, 429, 429 }));
    EXPECT_EQ(taken.codes, free.codes);
    EXPECT_EQ(taken.answers, free.answers);
    // Only the mail differs, and only the address's owner reads that.
    ASSERT_EQ(free.subjects.size(), 2u);
    ASSERT_EQ(taken.subjects.size(), 2u);
    EXPECT_NE(taken.subjects, free.subjects);

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, AskingAboutManyAddressesMeetsTheAccountLimitTakenOrFree) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    const std::vector<std::string> addresses{
        "one@example.com", "two@example.com", "three@example.com", "four@example.com" };
    const AskedAddresses free = AskForEach(
        addresses, false, Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow, "3");
    const AskedAddresses taken = AskForEach(
        addresses, true, Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow, "3");

    EXPECT_EQ(free.codes, (std::vector<int>{ 200, 200, 200, 429 }));
    EXPECT_EQ(taken.codes, free.codes);
    EXPECT_EQ(taken.answers, free.answers);
    EXPECT_EQ(free.subjects.size(), 3u);
    EXPECT_EQ(taken.subjects.size(), 3u);

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, PastTheGuessLimitEvenTheRightPasswordIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoGuessLimit", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthLoginMaxFailuresPerEmailPerWindow, "2");
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        for (int i = 0; i < 2; ++i) {
            crow::response wrong = AskToMove(endpointHelper, "new_email@example.com", "guess");
            EXPECT_EQ(wrong.code, 401);
            EXPECT_EQ(TypeOf(wrong), ErrorCodes::kInvalidCredentials);
        }
        crow::response refused = AskToMove(endpointHelper, "new_email@example.com", "MyPassword!");

        EXPECT_EQ(refused.code, 429);
        EXPECT_EQ(TypeOf(refused), ErrorCodes::kTooManyAttempts);
        EXPECT_EQ(Lookup(transaction, testDb, personId).firstName, "First")
            << "a refused change changes nothing";
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        EXPECT_EQ(attempts.RecentFailureCountForEmail(transaction, Auth::LoginGate::AccountKey(personId),
                      DbSchema::kLoginAttemptsKindCurrentPassword, kHourUs), 2);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM auth_events WHERE kind = $1 AND person_id = $2",
                      std::string(DbSchema::kAuthEventsKindLoginFailure),
                      std::to_string(personId)), "2");

        // The names still save while the address is unchanged.
        crow::response unchanged = AskToMove(endpointHelper, info.email, "");
        EXPECT_EQ(unchanged.code, 200);
        EXPECT_EQ(Lookup(transaction, testDb, personId).firstName, "Renamed");
    });

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, GuessesAreLoggedAndNeverLockTheOwnerOut) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoGuessesNeverLock", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAuthAccountLockoutAfterFailures, "2");
        secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "example.test");  // sign-in needs it
        secrets->AddSecret(transaction, Secrets::kAuthLoginMaxFailuresPerEmailPerWindow, "2");
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");
        auto eventCount = [&](std::string_view kind) {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT COUNT(*) FROM auth_events WHERE kind = $1 AND person_id = $2 "
                "AND ip = $3 AND user_agent = $4",
                std::string(kind), std::to_string(personId),
                std::string("10.0.0.1"), std::string("Guesser/1.0"));
        };
        auto guess = [&](const std::string& password) {
            return AskToMove(
                endpointHelper, "new_email@example.com", password, "Guesser/1.0", "10.0.0.1");
        };

        EXPECT_EQ(guess("guess").code, 401);
        EXPECT_EQ(guess("guess").code, 401);
        EXPECT_EQ(eventCount(DbSchema::kAuthEventsKindLoginFailure), "2");

        // Refused before the password is looked at, and not logged again.
        EXPECT_EQ(guess("MyPassword!").code, 429);
        EXPECT_EQ(eventCount(DbSchema::kAuthEventsKindLoginFailure), "2");

        EXPECT_EQ(eventCount(DbSchema::kAuthEventsKindAccountLocked), "0");
        EXPECT_EQ(Post(endpointHelper, "/api/login", Json::JsonObject{
            { "email", info.email },
            { "password", std::string("MyPassword!") },
            { "remember", false } }).code, 200);
    });

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, GuessesCountAgainstTheAddressTheyComeFrom) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoGuessesPerIp", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthLoginMaxFailuresPerIpPerWindow, "1");
        SignIn(transaction, testDb, endpointHelper,
            Auth::PersonInfo{ "first@example.com", "One", "Member" }, "MyPassword!");
        EXPECT_EQ(AskToMove(endpointHelper, "new@example.com", "guess", "", "10.0.0.1").code, 401);

        // Another member, with no failures of their own.
        SignIn(transaction, testDb, endpointHelper,
            Auth::PersonInfo{ "second@example.com", "Two", "Member" }, "MyPassword!");

        EXPECT_EQ(AskToMove(endpointHelper, "new@example.com", "MyPassword!", "", "10.0.0.1").code, 429);
        EXPECT_EQ(AskToMove(endpointHelper, "new@example.com", "MyPassword!", "", "10.0.0.2").code, 200);
    });

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, PastTheCapForANewAddressNoMailIsSent) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoAddressCap", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow, "2");
        // Two members between them use up the address's mails.
        SignIn(transaction, testDb, endpointHelper,
            Auth::PersonInfo{ "first@example.com", "One", "Member" }, "MyPassword!");
        EXPECT_EQ(AskToMove(endpointHelper, "victim@example.com", "MyPassword!").code, 200);
        const int64_t personId = SignIn(transaction, testDb, endpointHelper,
            Auth::PersonInfo{ "second@example.com", "Two", "Member" }, "MyPassword!");
        EXPECT_EQ(Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("victim@example.com") },
            { "current_password", std::string("MyPassword!") } }).code, 200);

        crow::response refused = AskToMove(endpointHelper, "Victim@Example.com", "MyPassword!");

        EXPECT_EQ(refused.code, 429);
        EXPECT_EQ(TypeOf(refused), ErrorCodes::kTooManyAttempts);
        EXPECT_EQ(Lookup(transaction, testDb, personId).firstName, "Two");
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 2u);
        EXPECT_EQ(AskToMove(endpointHelper, "free@example.com", "MyPassword!").code, 200)
            << "another address is not capped";
    });

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, PastTheCapForTheAccountNoMailIsSent) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoAccountCap", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow, "2");
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        // Saving the unchanged address never counts.
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(AskToMove(endpointHelper, info.email, "").code, 200);
        }
        for (int i = 0; i < 2; ++i) {
            EXPECT_EQ(AskToMove(endpointHelper, "stranger" + std::to_string(i) + "@example.com",
                                "MyPassword!").code, 200);
        }
        crow::response refused = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
            { "email", std::string("stranger2@example.com") },
            { "current_password", std::string("MyPassword!") },
            { "first_name", std::string("Again") } });

        EXPECT_EQ(refused.code, 429);
        EXPECT_EQ(TypeOf(refused), ErrorCodes::kTooManyAttempts);
        EXPECT_EQ(Lookup(transaction, testDb, personId).firstName, "Renamed");
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 2u);
        EXPECT_EQ(AskToMove(endpointHelper, info.email, "").code, 200);
    });

    Auth::ServerConfig::Shutdown();
}

// A User-Agent the database refuses (not UTF-8) fails the request after the
// password was checked. The guess, and the mail, still count.
TEST(SetUserInfoTest, ARequestThatFailsLaterStillCounts) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoFailureCounts", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.KeepEachTransactionApart();
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        EXPECT_EQ(AskToMove(endpointHelper, "new_email@example.com", "guess", "\xff").code, 401);
        EXPECT_EQ(AskToMove(endpointHelper, "new_email@example.com", "MyPassword!", "\xff").code, 401);

        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        EXPECT_EQ(attempts.RecentFailureCountForEmail(transaction, Auth::LoginGate::AccountKey(personId),
                      DbSchema::kLoginAttemptsKindCurrentPassword, kHourUs), 1);
        EXPECT_EQ(attempts.RecentAttemptCountForEmail(transaction, "new_email@example.com",
                      DbSchema::kLoginAttemptsKindEmailChange, kHourUs), 1);
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 1u);
    });

    Auth::ServerConfig::Shutdown();
}

TEST(SetUserInfoTest, SetUserInfoNoUser) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UpdateUserInfoNoUser", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        // No session cookie

        Json::JsonObject body;
        body["first_name"] = "NewFirst";

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/set_user_info";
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

// Phase 3.9 of the security review: even if the request body contains a
// person_id, the endpoint must operate on the SESSION user — never on
// some other person's row. This regression sets up two users, logs in
// as user A, and POSTs a body that includes user B's id along with
// new field values. We expect user A's record to update and user B's
// record to be untouched.
TEST(SetUserInfoTest, SetUserInfoIgnoresPersonIdInBody) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoIgnoresPersonIdInBody",
        [&](Transaction& transaction) {
            EndpointTestHelper endpointHelper(transaction, testDb);

            auto secrets = endpointHelper.GetSecretsHelper();
            secrets->AddSecret(transaction,
                Secrets::kAuthSessionMaxDuractioninMicros,
                std::to_string(15LL * 60LL * 1000000LL));

            Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());

            // User A — the session user.
            Auth::PersonInfo aInfo{ "victim_a@example.com", "AFirst", "ALast" };
            personHelper.CreateFullyValidatedUser(transaction, aInfo, "Password!");

            // User B — the target the attacker is trying to mutate.
            Auth::PersonInfo bInfo{ "victim_b@example.com", "BFirst", "BLast" };
            personHelper.CreateFullyValidatedUser(transaction, bInfo, "Password!");

            int64_t aId = std::stoll(
                transaction.RunSqlStatementReturningOneRow(
                    "SELECT id FROM people WHERE email = $1", aInfo.email)
                    .at("id"));
            int64_t bId = std::stoll(
                transaction.RunSqlStatementReturningOneRow(
                    "SELECT id FROM people WHERE email = $1", bInfo.email)
                    .at("id"));

            // Log in as user A.
            std::string sessionToken;
            ASSERT_TRUE(personHelper.CreateSessionToken(
                transaction, secrets, aInfo.email, sessionToken));
            auto cookieMgr = endpointHelper.GetCookieManagerTest();
            Auth::CookieProperties cp;
            cp.path = "/";
            cp.sameSite = Auth::CookieSameSitePolicy::None;
            cookieMgr->SetCookie("session_token", sessionToken, cp);

            // POST a body that names user B's id and fresh field values.
            Json::JsonObject body;
            body["id"] = static_cast<int64_t>(bId);
            body["person_id"] = static_cast<int64_t>(bId);
            body["email"] = "attacker_picked@example.com";
            body["current_password"] = "Password!";
            body["first_name"] = "Attacker";
            body["last_name"] = "Renamed";

            crow::request req;
            req.method = crow::HTTPMethod::POST;
            req.url = "/api/set_user_info";
            req.body = Json::Value(std::move(body)).ToString();
            crow::response resp;
            endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
            ThreadPool::GetInstance().Shutdown();
            EXPECT_EQ(resp.code, 200);

            // User A's row was updated (the session user, not the body's
            // id); the new email waits for its confirmation link, which went
            // to it as user A's change.
            Auth::PersonInfo aAfter;
            ASSERT_TRUE(personHelper.LookupPerson(transaction, aId, aAfter));
            EXPECT_EQ(aAfter.email, aInfo.email);
            const auto& messages = endpointHelper.GetMailHelper()->GetMessages();
            ASSERT_EQ(messages.size(), 1u);
            EXPECT_EQ(messages[0].GetTo()[0].address, "attacker_picked@example.com");
            EXPECT_THAT(messages[0].GetBodyHtml(),
                        ::testing::HasSubstr("email=victim_a%40example.com"));
            EXPECT_EQ(aAfter.firstName, "Attacker");
            EXPECT_EQ(aAfter.lastName, "Renamed");

            // User B's row is untouched.
            Auth::PersonInfo bAfter;
            ASSERT_TRUE(personHelper.LookupPerson(transaction, bId, bAfter));
            EXPECT_EQ(bAfter.email, bInfo.email);
            EXPECT_EQ(bAfter.firstName, bInfo.firstName);
            EXPECT_EQ(bAfter.lastName, bInfo.lastName);
        });

    Auth::ServerConfig::Shutdown();
}

// VAMP parity Phase 25.
TEST(SetUserInfoTest, AReservedAddressIsRefusedAndChangesNothing) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetUserInfoReserved", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Auth::PersonInfo info{ "info_user@example.com", "First", "Last" };
        const int64_t personId = SignIn(transaction, testDb, endpointHelper, info, "MyPassword!");

        for (const std::string& email : {
                 std::string("no-sign-in-999@no-sign-in.invalid"),
                 std::string("Merged-7@MERGED.invalid") }) {
            crow::response resp = Post(endpointHelper, "/api/set_user_info", Json::JsonObject{
                { "email", email },
                { "current_password", std::string("MyPassword!") },
                { "first_name", std::string("NewFirst") } });

            EXPECT_EQ(resp.code, 400) << email;
            EXPECT_EQ(Json::Value::FromText(resp.body)["detail"].Get<std::string>(),
                      "Enter an email address you can receive mail at.");
        }

        Auth::PersonInfo after = Lookup(transaction, testDb, personId);
        EXPECT_EQ(after.email, "info_user@example.com");
        EXPECT_EQ(after.firstName, "First");
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
    });

    Auth::ServerConfig::Shutdown();
}

// Multi-tenant Phase 12: what the platform's support may not do on a client's site.
TEST(SetUserInfoTest, SupportHasNoAccountDetailsToChange) {
    WithConsole("set_user_infoSupport", [](ConsoleDeployment& server) {
        server.OpenAsSupport("one");
        const auto reply = server.Post("one", "set_user_info",
            R"({"first_name":"Real","last_name":"Person","email":"mine@example.com"})");
        EXPECT_EQ(reply.code, 403) << reply.body;
        EXPECT_EQ(reply.Problem(), "support_cannot_change");
        EXPECT_EQ(server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT first_name FROM people WHERE email LIKE 'platform-support@%'"), "Platform");
    });
}

} // namespace
} // namespace Endpoints