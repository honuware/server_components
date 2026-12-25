#include "register.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/auth/person.h"
#include "db_schema/login_attempts.h"
#include "db_schema/people.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/password_rules_test_util.h"
#include "endpoints/registration_hooks.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "sql_util/table_helpers/people.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

crow::response PostRegister(
    EndpointTestHelper& endpointHelper, const std::string& body, const std::string& ip = "",
    const std::string& url = "/api/register") {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = url;
    req.body = body;
    req.remote_ip_address = ip;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

std::string AccountBody(const std::string& email, const std::string& firstName = "Alice") {
    return Json::Value(Json::JsonObject{
        {"first_name", Json::Value(firstName)},
        {"last_name", Json::Value("Smith")},
        {"email", Json::Value(email)},
        {"password", Json::Value("Password123!")},
    }).ToString();
}

void AddRequests(Transaction& transaction, TestDatabaseUtil& testDb, int count,
                 const std::string& email, const std::string& ip) {
    TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
    for (int i = 0; i < count; ++i) {
        attempts.RecordAttempt(transaction, email, ip,
            DbSchema::kLoginAttemptsKindRegister, /*success=*/true);
    }
}

bool HasAccount(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email) {
    return !TableHelpers::People(testDb.GetDatabaseHelper())
        .LookupPersonByEmail(transaction, email).empty();
}

TEST(RegisterTest, ANewPersonGetsAnAccountAndOneEmail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterNew", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        crow::response resp = PostRegister(
            endpointHelper, AccountBody("alice@example.com"), "10.0.0.7");

        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.body, "");
        EXPECT_TRUE(HasAccount(transaction, testDb, "alice@example.com"));
        ASSERT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 1u);
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages()[0].GetTo()[0].address,
                  "alice@example.com");
        // And it was counted, for the address and for the IP.
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        constexpr int64_t kHour = 3600LL * 1000000LL;
        EXPECT_EQ(attempts.RecentAttemptCountForEmail(transaction, "alice@example.com",
                      DbSchema::kLoginAttemptsKindRegister, kHour), 1);
        EXPECT_EQ(attempts.RecentAttemptCountForIp(transaction, "10.0.0.7",
                      DbSchema::kLoginAttemptsKindRegister, kHour), 1);
    });
}

TEST(RegisterTest, ARefusedPasswordGetsTheSameAnswerWhetherOrNotTheAddressHasAnAccount) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterPasswordRefused", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto leaks = Endpoints::Test::UseRealPasswordRules(endpointHelper);
        Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{"known@example.com", "Known", "Person"}, "pw");

        // AccountBody's "Password123!" is 12 characters.
        crow::response known = PostRegister(endpointHelper, AccountBody("known@example.com"));
        crow::response unknown = PostRegister(endpointHelper, AccountBody("unknown@example.com"));

        EXPECT_EQ(known.code, 400);
        EXPECT_EQ(unknown.body, known.body);
        const Json::Value refusal = Json::Value::FromText(known.body);
        EXPECT_EQ(refusal["type"].Get<std::string>(), "validation_error");
        EXPECT_EQ(refusal["field"].Get<std::string>(), "password");
        EXPECT_EQ(refusal["constraint"].Get<std::string>(), "too_short");
        EXPECT_FALSE(HasAccount(transaction, testDb, "unknown@example.com"));
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
        EXPECT_TRUE(leaks->asked.empty());
    });
}

TEST(RegisterTest, TheNameTypedAndLeakedPasswordsAreRefusedAndAGoodOneMakesTheAccount) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterPasswordRules", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto leaks = Endpoints::Test::UseRealPasswordRules(endpointHelper);
        leaks->leaked = { "correct horse battery staple" };
        const auto registerWith = [&](const std::string& password) {
            return PostRegister(endpointHelper, Json::Value(Json::JsonObject{
                {"first_name", Json::Value("Melody")},
                {"last_name", Json::Value("Smith")},
                {"email", Json::Value("river@example.com")},
                {"password", Json::Value(password)} }).ToString());
        };
        const auto rule = [&](const std::string& password) {
            crow::response resp = registerWith(password);
            EXPECT_EQ(resp.code, 400) << password;
            return Json::Value::FromText(resp.body)["constraint"].Get<std::string>();
        };
        EXPECT_EQ(rule("a melody at midnight"), "contains_name");
        EXPECT_EQ(rule("down by the river bank"), "contains_name");
        EXPECT_EQ(rule("correct horse battery staple"), "leaked");
        EXPECT_FALSE(HasAccount(transaction, testDb, "river@example.com"));

        EXPECT_EQ(registerWith("violet harbour kettle").code, 200);
        EXPECT_TRUE(HasAccount(transaction, testDb, "river@example.com"));
        EXPECT_THAT(leaks->asked, testing::ElementsAre(
            "correct horse battery staple", "violet harbour kettle"));
    });
}

// C12: nothing in the answer says whether an address has an account.
TEST(RegisterTest, AnAddressWithAnAccountGetsTheAnswerANewOneGets) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterKnownAddress", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        std::vector<std::string> hooked;
        auto hook = std::make_shared<PostRegisterHook>();
        hook->onRegistered = [&hooked](EndpointAuthHelper&, Transaction&, std::int64_t,
                                       std::string_view email) { hooked.emplace_back(email); };
        endpointHelper.GetWebApp().SetService<PostRegisterHook>(hook);
        Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{"known@example.com", "Known", "Person"}, "pw");
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const KeyValueTable before = people.LookupPersonByEmail(transaction, "known@example.com");
        const size_t peopleBefore = people.GetPeople(transaction).size();

        // Spaces around it: an email can't be sent to that, whoever has it.
        crow::response knownSpaced =
            PostRegister(endpointHelper, AccountBody(" known@example.com "));
        crow::response unknownSpaced =
            PostRegister(endpointHelper, AccountBody(" unknown@example.com "));
        EXPECT_EQ(knownSpaced.code, unknownSpaced.code);
        EXPECT_EQ(knownSpaced.body, unknownSpaced.body);
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());

        // Capitals don't make it another address, or another answer.
        crow::response known = PostRegister(endpointHelper, AccountBody("Known@Example.com"));
        EXPECT_EQ(people.GetPeople(transaction).size(), peopleBefore);
        crow::response unknown = PostRegister(endpointHelper, AccountBody("unknown@example.com"));

        EXPECT_EQ(known.code, 200) << known.body;
        EXPECT_EQ(known.code, unknown.code);
        EXPECT_EQ(known.body, unknown.body);
        ASSERT_EQ(known.headers.size(), unknown.headers.size());
        for (const auto& [name, value] : known.headers) {
            EXPECT_EQ(unknown.get_header_value(name), value) << name;
        }

        // The account is untouched, its password above all.
        EXPECT_EQ(people.LookupPersonByEmail(transaction, "known@example.com"), before);
        // Each address got one email; only the owner's says there is an account.
        const auto& messages = endpointHelper.GetMailHelper()->GetMessages();
        ASSERT_EQ(messages.size(), 2u);
        EXPECT_EQ(messages[0].GetTo()[0].address, "known@example.com");
        EXPECT_NE(messages[0].GetSubject().find("You already have"), std::string::npos);
        EXPECT_EQ(messages[1].GetTo()[0].address, "unknown@example.com");
        EXPECT_EQ(messages[1].GetSubject().find("You already have"), std::string::npos);
        // The app's hook is for new accounts.
        EXPECT_EQ(hooked, std::vector<std::string>{"unknown@example.com"});
    });
}

// Only a new account's email has the name in it, so a name an email can't hold
// must not be found out there.
TEST(RegisterTest, WhateverTheNameBothKindsOfAddressGetOneAnswer) {
    TestDatabaseUtil testDb;
    const std::vector<std::string> names = {
        "The \"Om\"", "Two\r\nLines", "One\nLine feed", "Back\\slash", "A <b>tag</b>", "a@b, c",
        "Jos\xc3\xa9", std::string(5000, 'x')};
    for (const std::string& name : names) {
        testDb.RunInTransaction("RegisterAnyName", [&](Transaction& transaction) {
            EndpointTestHelper endpointHelper(transaction, testDb);
            Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
                transaction, Auth::PersonInfo{"known@example.com", "Known", "Person"}, "pw");

            crow::response known =
                PostRegister(endpointHelper, AccountBody("known@example.com", name));
            crow::response unknown =
                PostRegister(endpointHelper, AccountBody("unknown@example.com", name));

            EXPECT_EQ(known.code, unknown.code) << name;
            EXPECT_EQ(known.body, unknown.body) << name;
            // Either both were answered with an email, or neither was.
            const auto& messages = endpointHelper.GetMailHelper()->GetMessages();
            EXPECT_EQ(messages.size(), known.code == 200 ? 2u : 0u) << name;
            EXPECT_EQ(HasAccount(transaction, testDb, "unknown@example.com"),
                      known.code == 200) << name;
            // What was answered 200 is an email that can really be sent.
            for (const auto& message : messages) {
                EXPECT_NO_THROW((void)Mail::MailMessageText(message)) << name;
            }
        });
    }
}

// The caller is told of a failure that can't depend on which of the two emails it
// was, and never of one that can.
TEST(RegisterTest, AMailServerThatFailsGivesBothKindsOfAddressOneAnswer) {
    TestDatabaseUtil testDb;
    const std::vector<std::pair<std::exception_ptr, int>> failures = {
        {std::make_exception_ptr(Mail::MailNotSentError("nobody there")), 400},
        {std::make_exception_ptr(Mail::Test::RefusedBeforeMessage("550 no such user")), 400},
        {std::make_exception_ptr(std::runtime_error("554 looks like spam")), 200},
    };
    for (const auto& [failure, code] : failures) {
        const std::exception_ptr thrown = failure;
        const int expected = code;
        testDb.RunInTransaction("RegisterMailFails", [&](Transaction& transaction) {
            EndpointTestHelper endpointHelper(transaction, testDb);
            Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
                transaction, Auth::PersonInfo{"known@example.com", "Known", "Person"}, "pw");

            endpointHelper.GetMailHelper()->FailWith(thrown);
            crow::response known = PostRegister(endpointHelper, AccountBody("known@example.com"));
            crow::response unknown =
                PostRegister(endpointHelper, AccountBody("unknown@example.com"));

            EXPECT_EQ(unknown.code, expected) << unknown.body;
            EXPECT_EQ(known.code, unknown.code);
            EXPECT_EQ(known.body, unknown.body);
            // The mail server's own words are for the log.
            EXPECT_EQ(unknown.body.find("no such user"), std::string::npos);
            EXPECT_FALSE(HasAccount(transaction, testDb, "unknown@example.com"));

            endpointHelper.GetMailHelper()->FailWith(nullptr);
            EXPECT_EQ(PostRegister(endpointHelper, AccountBody("unknown@example.com")).code, 200);
            EXPECT_TRUE(HasAccount(transaction, testDb, "unknown@example.com"));
        });
    }
}

// Registering twice, the first email never opened.
TEST(RegisterTest, AnAccountNotYetVerifiedGetsTheSameAnswerToo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterTwice", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        crow::response first = PostRegister(endpointHelper, AccountBody("alice@example.com"));
        crow::response second = PostRegister(endpointHelper, AccountBody("alice@example.com"));

        EXPECT_EQ(first.code, 200) << first.body;
        EXPECT_EQ(second.code, first.code) << second.body;
        EXPECT_EQ(second.body, first.body);
        const auto& messages = endpointHelper.GetMailHelper()->GetMessages();
        ASSERT_EQ(messages.size(), 2u);
        EXPECT_NE(messages[1].GetSubject().find("You already have"), std::string::npos);
    });
}

TEST(RegisterTest, OneRequestUnderTheLimitWorksAndTheNextIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterAtLimit", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        AddRequests(transaction, testDb, 19, "", "10.0.0.1");

        EXPECT_EQ(PostRegister(endpointHelper, AccountBody("last@example.com"), "10.0.0.1").code,
                  200);
        crow::response refused =
            PostRegister(endpointHelper, AccountBody("over@example.com"), "10.0.0.1");

        EXPECT_EQ(refused.code, 429);
        EXPECT_FALSE(HasAccount(transaction, testDb, "over@example.com"));
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 1u);
        // Somewhere else, the same person can.
        EXPECT_EQ(PostRegister(endpointHelper, AccountBody("over@example.com"), "10.0.0.2").code,
                  200);
    });
}

TEST(RegisterTest, OverTheLimitForAnAddressNothingIsMadeOrSent) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterEmailLimit", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        AddRequests(transaction, testDb, 5, "victim@example.com", "10.0.0.1");

        // Capitals and spaces don't make it another address.
        for (const char* email : {"victim@example.com", " Victim@Example.com "}) {
            crow::response resp =
                PostRegister(endpointHelper, AccountBody(email), "203.0.113.9");
            EXPECT_EQ(resp.code, 429) << email;
            EXPECT_EQ(Json::Value::FromText(resp.body)["type"].Get<std::string>(),
                      ErrorCodes::kTooManyAttempts);
        }
        EXPECT_FALSE(HasAccount(transaction, testDb, "victim@example.com"));
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
    });
}

TEST(RegisterTest, TheRefusalIsTheSameForAKnownAddressAndAnUnknownOne) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterSameRefusal", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{"known@example.com", "Known", "Person"}, "pw");
        AddRequests(transaction, testDb, 5, "known@example.com", "");
        AddRequests(transaction, testDb, 5, "unknown@example.com", "");

        crow::response known = PostRegister(endpointHelper, AccountBody("known@example.com"));
        crow::response unknown = PostRegister(endpointHelper, AccountBody("unknown@example.com"));
        EXPECT_EQ(known.code, 429);
        EXPECT_EQ(known.code, unknown.code);
        EXPECT_EQ(known.body, unknown.body);
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());

        // And it is the password reset's own answer.
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        for (int i = 0; i < 5; ++i) {
            attempts.RecordAttempt(transaction, "known@example.com", "",
                DbSchema::kLoginAttemptsKindPasswordResetRequest, /*success=*/true);
        }
        crow::response reset = PostRegister(
            endpointHelper, AccountBody("known@example.com"), "", "/api/forgot_password");
        EXPECT_EQ(reset.code, known.code);
        EXPECT_EQ(reset.body, known.body);
    });
}

// A failure takes its transaction with it, so the request must have been counted
// by then.
TEST(RegisterTest, ARequestThatFailsCountsTowardsTheLimit) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterCountsFailures", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Json::Value noPassword(Json::JsonObject{
            {"first_name", Json::Value("Alice")},
            {"last_name", Json::Value("Smith")},
            {"email", Json::Value("alice@example.com")},
        });
        for (int i = 0; i < 5; ++i) {
            EXPECT_EQ(PostRegister(endpointHelper, noPassword.ToString()).code, 400) << i;
        }
        EXPECT_EQ(PostRegister(endpointHelper, AccountBody("alice@example.com")).code, 429);
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
    });
}

// Somebody choosing a password in good faith can be refused several times, as only
// the first rule not met is named.
TEST(RegisterTest, APasswordTheRulesRefuseUsesUpNoSignUp) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterRefusedNotCounted", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto leaks = Endpoints::Test::UseRealPasswordRules(endpointHelper);
        leaks->leaked = {
            "correct horse battery staple", "purple monkey dishwasher", "the quick brown fox" };
        // One sign-up left for the address, and one for the IP.
        AddRequests(transaction, testDb, 4, "melody@example.com", "");
        AddRequests(transaction, testDb, 19, "", "10.0.0.1");
        const auto registerWith = [&](const std::string& password) {
            return PostRegister(endpointHelper, Json::Value(Json::JsonObject{
                {"first_name", Json::Value("Melody")},
                {"last_name", Json::Value("Smith")},
                {"email", Json::Value("melody@example.com")},
                {"password", Json::Value(password)} }).ToString(), "10.0.0.1");
        };
        for (const auto& [password, rule] : std::vector<std::pair<std::string, std::string>>{
                 {"melody", "too_short"},
                 {"a melody at midnight", "contains_name"},
                 {"correct horse battery staple", "leaked"},
                 {"purple monkey dishwasher", "leaked"},
                 {"the quick brown fox", "leaked"} }) {
            crow::response refused = registerWith(password);
            ASSERT_EQ(refused.code, 400) << password << ": " << refused.body;
            EXPECT_EQ(Json::Value::FromText(refused.body)["constraint"].Get<std::string>(), rule);
        }

        EXPECT_EQ(registerWith("violet harbour kettle").code, 200);
        EXPECT_TRUE(HasAccount(transaction, testDb, "melody@example.com"));
        // That one did count. Over the limit, no password is looked at.
        EXPECT_EQ(registerWith("violet harbour kettle").code, 429);
        EXPECT_EQ(registerWith("melody").code, 429);
    });
}

TEST(RegisterTest, AfterTheWindowTheAddressCanRegister) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterWindowPasses", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        AddRequests(transaction, testDb, 5, "alice@example.com", "10.0.0.1");
        EXPECT_EQ(PostRegister(endpointHelper, AccountBody("alice@example.com")).code, 429);
        // Just over the hour the password reset counts over.
        transaction.RunSqlStatement(
            "UPDATE login_attempts SET attempted_at = attempted_at - 3601000000 "
            "WHERE kind = 'register'");
        EXPECT_EQ(PostRegister(endpointHelper, AccountBody("alice@example.com")).code, 200);
    });
}

TEST(RegisterTest, AnEmptyBodyIsAnswered) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterEmptyBody", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        crow::response resp = PostRegister(endpointHelper, "");
        EXPECT_EQ(resp.code, 400);
        EXPECT_TRUE(resp.is_completed());
    });
}

}  // namespace
}  // namespace Endpoints
