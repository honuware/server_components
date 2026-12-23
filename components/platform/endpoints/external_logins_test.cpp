#include "external_logins.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/external_login_linker.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/auth_events.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "util/json_value.h"
#include "util/thread_pool.h"

// VAMP Phase 22.5: My Account's Sign-in methods.

namespace Endpoints {
namespace {

using ::testing::HasSubstr;

crow::response Call(EndpointTestHelper& helper, crow::HTTPMethod method,
                    const std::string& path, const std::string& body = "") {
    crow::request req;
    req.method = method;
    req.url = path;
    req.body = body;
    req.add_header("User-Agent", "UnitTestUA/22");
    crow::response resp;
    helper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

std::string RemoveBody(int64_t id) {
    return Json::Value(Json::JsonObject{ {"id", Json::Value(id)} }).ToString();
}

// Signing in sets cookies, and the cookies read the server's mode.
struct TestServerMode {
    TestServerMode() {
        Auth::ServerConfig::Shutdown();
        Auth::ServerConfig::InitializeTestMode();
    }
    ~TestServerMode() { Auth::ServerConfig::Shutdown(); }
};

int64_t AddLink(TestDatabaseUtil& testDb, Transaction& transaction, int64_t personId,
                const std::string& provider, const std::string& subject) {
    return TableHelpers::PersonExternalLogins(testDb.GetDatabaseHelper())
        .AddLink(transaction, personId, provider, subject, "person@example.com");
}

TEST(ExternalLoginsEndpointTest, SignedOutCallersAreSentToSignIn) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsSignedOut", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/external_logins").code, 401);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", RemoveBody(1)).code, 401);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove").code, 401);
        const crow::response notJson =
            Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", "{{{");
        EXPECT_EQ(notJson.code, 401);
        EXPECT_THAT(notJson.body, HasSubstr("not_authenticated"));
    });
}

TEST(ExternalLoginsEndpointTest, ListShowsOnlyThePersonsOwnLinks) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsList", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const int64_t other = people.AddPerson(transaction, "other@example.com", "O", "T", "hash");
        const int64_t mine = AddLink(testDb, transaction, me, "google", "g-me");
        AddLink(testDb, transaction, me, "microsoft", "m-me");
        AddLink(testDb, transaction, other, "google", "g-other");

        crow::response resp = Call(helper, crow::HTTPMethod::Get, "/api/external_logins");

        ASSERT_EQ(resp.code, 200);
        Json::Value body = Json::Value::FromText(resp.body);
        const Json::JsonArray& links = *body.Get<Json::JsonObject>().at("links").TryGetArray();
        ASSERT_EQ(links.size(), 2u);
        EXPECT_EQ(links[0].Get<Json::JsonObject>().at("id").Get<int64_t>(), mine);
        EXPECT_EQ(links[0].Get<Json::JsonObject>().at("provider").Get<std::string>(), "google");
        EXPECT_EQ(links[1].Get<Json::JsonObject>().at("provider").Get<std::string>(), "microsoft");
        EXPECT_TRUE(links[0].Get<Json::JsonObject>().count("linked_us") == 1);
        EXPECT_TRUE(links[0].Get<Json::JsonObject>().count("last_used_us") == 1);
        // Never the provider's subject.
        EXPECT_THAT(resp.body, ::testing::Not(HasSubstr("g-me")));
        EXPECT_EQ(body.Get<Json::JsonObject>().at("has_password").Get<bool>(),
                  Auth::ExternalLoginLinker(testDb.GetDatabaseHelper()).HasPassword(transaction, me));
    });
}

TEST(ExternalLoginsEndpointTest, HasPasswordIsFalseForAnAccountMadeByAProvider) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsNoPassword", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        TableHelpers::People(testDb.GetDatabaseHelper()).UpdatePassword(transaction, me, "");

        crow::response resp = Call(helper, crow::HTTPMethod::Get, "/api/external_logins");

        ASSERT_EQ(resp.code, 200);
        EXPECT_FALSE(Json::Value::FromText(resp.body).Get<Json::JsonObject>().at("has_password").Get<bool>());
    });
}

TEST(ExternalLoginsEndpointTest, RemoveTakesAwayOneOfTheLinksAndRecordsIt) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemove", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        const int64_t google = AddLink(testDb, transaction, me, "google", "g-me");
        AddLink(testDb, transaction, me, "microsoft", "m-me");

        crow::response resp = Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", RemoveBody(google));

        EXPECT_EQ(resp.code, 200);
        TableHelpers::PersonExternalLogins logins(testDb.GetDatabaseHelper());
        ASSERT_EQ(logins.ListForPerson(transaction, me).size(), 1u);
        EXPECT_EQ(logins.ListForPerson(transaction, me)[0].at("provider"), "microsoft");
        const KeyValueTable event = transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT detail_json FROM auth_events WHERE kind = 'external_login_removed'")[0];
        EXPECT_THAT(event.at("detail_json"), HasSubstr("google"));
    });
}

TEST(ExternalLoginsEndpointTest, RemoveRefusesTheLastWayIn) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsLastWay", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        TableHelpers::People(testDb.GetDatabaseHelper()).UpdatePassword(transaction, me, "");
        const int64_t only = AddLink(testDb, transaction, me, "google", "g-me");

        crow::response resp = Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", RemoveBody(only));

        EXPECT_EQ(resp.code, 400);
        EXPECT_THAT(resp.body, HasSubstr("Forgot password"));
        EXPECT_EQ(TableHelpers::PersonExternalLogins(testDb.GetDatabaseHelper())
                      .CountForPerson(transaction, me), 1);
    });
}

TEST(ExternalLoginsEndpointTest, RemoveWorksOnTheOnlyLinkWhenThereIsAPassword) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemoveWithPassword", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        TableHelpers::People(testDb.GetDatabaseHelper()).UpdatePassword(transaction, me, "a-password-hash");
        const int64_t only = AddLink(testDb, transaction, me, "google", "g-me");

        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", RemoveBody(only)).code, 200);
    });
}

TEST(ExternalLoginsEndpointTest, RemoveCanNotTouchAnotherPersonsLink) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemoveStranger", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const int64_t other = people.AddPerson(transaction, "other@example.com", "O", "T", "hash");
        const int64_t theirs = AddLink(testDb, transaction, other, "google", "g-other");
        AddLink(testDb, transaction, me, "google", "g-me");

        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", RemoveBody(theirs)).code, 404);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", RemoveBody(999999)).code, 404);
        EXPECT_EQ(TableHelpers::PersonExternalLogins(testDb.GetDatabaseHelper())
                      .CountForPerson(transaction, other), 1);
    });
}

TEST(ExternalLoginsEndpointTest, RemoveNeedsAnId) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemoveNoId", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        helper.SignInAsNewPerson(transaction, "me@example.com");
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove").code, 400);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", "{}").code, 400);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove",
                       R"({"id":"seven"})").code, 400);
    });
}

TEST(ExternalLoginsEndpointTest, RemoveSaysWhenTheBodyIsNotJson) {
    TestServerMode serverMode;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemoveNotJson", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t me = helper.SignInAsNewPerson(transaction, "me@example.com");
        AddLink(testDb, transaction, me, "google", "g-me");

        const crow::response resp =
            Call(helper, crow::HTTPMethod::Post, "/api/external_logins/remove", "{{{");

        EXPECT_EQ(resp.code, 400);
        EXPECT_THAT(resp.body, HasSubstr("The body is not valid JSON."));
        EXPECT_THAT(resp.body, ::testing::Not(HasSubstr("not_authenticated")));
        EXPECT_EQ(TableHelpers::PersonExternalLogins(testDb.GetDatabaseHelper())
                      .CountForPerson(transaction, me), 1);
    });
}

}  // namespace
}  // namespace Endpoints
