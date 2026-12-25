#include "merge_people.h"

#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/people.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/person_merges.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "sql_util/table_helpers/person_merges.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"
#include "endpoints/console_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;

constexpr const char* kPreview = "/api/manage/merge_people/preview";
constexpr const char* kMerge = "/api/manage/merge_people";

int64_t PersonIdOf(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email) {
    return std::stoll(TableHelpers::People(testDb.GetDatabaseHelper())
                          .LookupPersonByEmail(transaction, email)
                          .at(std::string(DbSchema::kPeopleId)));
}

// Signs in as admin_merge@example.com and returns their id.
int64_t SignIn(
    Transaction& transaction,
    TestDatabaseUtil& testDb,
    EndpointTestHelper& endpointHelper,
    bool makeAdmin) {
    DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
                       std::to_string(15LL * 60LL * 1000000LL));

    Auth::PersonHelper personHelper(databaseHelper);
    Auth::PersonInfo info{"admin_merge@example.com", "Merge", "Admin"};
    personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");

    std::string sessionToken;
    EXPECT_TRUE(personHelper.CreateSessionToken(transaction, secrets, info.email, sessionToken));

    int64_t personId = PersonIdOf(transaction, testDb, info.email);
    TableHelpers::Roles roles(databaseHelper);
    int64_t adminRoleId = roles.AddRole(
        transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator");
    if (makeAdmin) {
        TableHelpers::RoleAssignments assignments(databaseHelper);
        assignments.AddRoleAssignment(transaction, personId, adminRoleId);
    }

    Auth::CookieProperties properties;
    properties.path = "/";
    properties.sameSite = Auth::CookieSameSitePolicy::None;
    endpointHelper.GetCookieManagerTest()->SetCookie("session_token", sessionToken, properties);
    return personId;
}

crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, const std::string& body) {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = url;
    req.body = body;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

std::string Ids(int64_t kept, int64_t duplicate) {
    return R"({"kept_person_id":)" + std::to_string(kept) + R"(,"duplicate_person_id":)" +
        std::to_string(duplicate) + "}";
}

// Two accounts, and a table of the kind an application has, with rows for the
// duplicate.
struct Scene {
    int64_t admin = 0;
    int64_t kept = 0;
    int64_t duplicate = 0;
};

Scene MakeScene(Transaction& transaction, TestDatabaseUtil& testDb, EndpointTestHelper& endpointHelper) {
    Scene scene;
    scene.admin = SignIn(transaction, testDb, endpointHelper, /*makeAdmin=*/true);
    TableHelpers::People people(testDb.GetDatabaseHelper());
    scene.kept = people.AddPerson(transaction, "keep@example.com", "Kay", "Keeper", "h");
    scene.duplicate = people.AddPerson(transaction, "dupe@example.com", "Dee", "Dupe", "h");
    transaction.RunSqlStatement(
        "CREATE TABLE merge_endpoint_bookings (id bigserial PRIMARY KEY, "
        "person_id bigint NOT NULL REFERENCES people(id), what text NOT NULL)");
    transaction.RunSqlStatement(
        "INSERT INTO merge_endpoint_bookings (person_id, what) VALUES ($1::bigint, 'a'), ($1::bigint, 'b'), ($2::bigint, 'c')",
        std::to_string(scene.duplicate), std::to_string(scene.kept));
    return scene;
}

int64_t BookingsOf(Transaction& transaction, int64_t personId) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM merge_endpoint_bookings WHERE person_id = $1::bigint", std::to_string(personId)));
}

class ServerConfigScope {
public:
    ServerConfigScope() {
        Auth::ServerConfig::Shutdown();
        Auth::ServerConfig::InitializeTestMode();
    }
    ~ServerConfigScope() { Auth::ServerConfig::Shutdown(); }
};

// ---- who may ----

TEST(MergePeopleTest, RequiresLogin) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAnon", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        EXPECT_EQ(Post(endpointHelper, kPreview, Ids(1, 2)).code, 401);
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(1, 2)).code, 401);
    });
}

TEST(MergePeopleTest, RequiresAdminAndChangesNothingWithout) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeNonAdmin", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignIn(transaction, testDb, endpointHelper, /*makeAdmin=*/false);
        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t kept = people.AddPerson(transaction, "keep@example.com", "Kay", "Keeper", "h");
        int64_t duplicate = people.AddPerson(transaction, "dupe@example.com", "Dee", "Dupe", "h");

        EXPECT_EQ(Post(endpointHelper, kPreview, Ids(kept, duplicate)).code, 403);
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(kept, duplicate)).code, 403);

        EXPECT_EQ(people.GetPersonById(transaction, duplicate).at(std::string(DbSchema::kPeopleEmail)),
                  "dupe@example.com");
        EXPECT_TRUE(TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                        .GetMergeOfDuplicate(transaction, duplicate).empty());
    });
}

// ---- the ids ----

TEST(MergePeopleTest, RefusesAMissingOrMalformedId) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeBadIds", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignIn(transaction, testDb, endpointHelper, /*makeAdmin=*/true);

        for (const char* body : {
                 "", "not json", "{}", R"({"kept_person_id":1})", R"({"duplicate_person_id":2})",
                 R"({"kept_person_id":"abc","duplicate_person_id":2})",
                 R"({"kept_person_id":0,"duplicate_person_id":2})",
                 R"({"kept_person_id":-3,"duplicate_person_id":2})" }) {
            EXPECT_EQ(Post(endpointHelper, kPreview, body).code, 400) << body;
            EXPECT_EQ(Post(endpointHelper, kMerge, body).code, 400) << body;
        }
    });
}

TEST(MergePeopleTest, AcceptsIdsSentAsText) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeTextIds", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);

        crow::response resp = Post(endpointHelper, kPreview,
            R"({"kept_person_id":")" + std::to_string(scene.kept) +
                R"(","duplicate_person_id":")" + std::to_string(scene.duplicate) + R"("})");

        EXPECT_EQ(resp.code, 200) << resp.body;
    });
}

TEST(MergePeopleTest, RefusesTheSameAccountTwice) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeSameAccount", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);

        EXPECT_EQ(Post(endpointHelper, kPreview, Ids(scene.kept, scene.kept)).code, 400);
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.kept, scene.kept)).code, 400);
    });
}

TEST(MergePeopleTest, AnAccountThatDoesNotExistIs404AndNothingChanges) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeMissingAccount", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);

        EXPECT_EQ(Post(endpointHelper, kPreview, Ids(scene.kept, 987654321)).code, 404);
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(987654321, scene.duplicate)).code, 404);

        EXPECT_EQ(BookingsOf(transaction, scene.duplicate), 2);
    });
}

// ---- preview ----

TEST(MergePeopleTest, PreviewShowsBothAccountsAndTheCountsAndChangesNothing) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergePreview", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        transaction.RunSqlStatement(
            "INSERT INTO sessions (person_id, expires_at) VALUES ($1::bigint, 0)",
            std::to_string(scene.duplicate));

        crow::response resp = Post(endpointHelper, kPreview, Ids(scene.kept, scene.duplicate));

        ASSERT_EQ(resp.code, 200) << resp.body;
        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_EQ(body["kept"]["email"].Get<std::string>(), "keep@example.com");
        EXPECT_EQ(body["kept"]["id"].Get<int64_t>(), scene.kept);
        EXPECT_EQ(body["duplicate"]["email"].Get<std::string>(), "dupe@example.com");
        EXPECT_EQ(body["duplicate"]["first_name"].Get<std::string>(), "Dee");
        EXPECT_EQ(body["moved"].Get<int64_t>(), 2);
        EXPECT_EQ(body["deleted"].Get<int64_t>(), 1);
        bool sawBookings = false;
        for (const auto& table : body["tables"].GetArray()) {
            if (table["table"].Get<std::string>() == "merge_endpoint_bookings") {
                sawBookings = true;
                EXPECT_EQ(table["column"].Get<std::string>(), "person_id");
                EXPECT_EQ(table["action"].Get<std::string>(), "move");
                EXPECT_EQ(table["moved"].Get<int64_t>(), 2);
            }
        }
        EXPECT_TRUE(sawBookings);
        EXPECT_FALSE(body.HasChild("merge_id"));
        // Nothing moved, nothing deactivated, nothing recorded.
        EXPECT_EQ(BookingsOf(transaction, scene.duplicate), 2);
        EXPECT_EQ(TableHelpers::People(testDb.GetDatabaseHelper())
                      .GetPersonById(transaction, scene.duplicate).at(std::string(DbSchema::kPeopleEmail)),
                  "dupe@example.com");
        EXPECT_TRUE(TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                        .GetMergeOfDuplicate(transaction, scene.duplicate).empty());
    });
}

// ---- merge ----

TEST(MergePeopleTest, MergeMovesTheRowsDeactivatesTheDuplicateAndRecordsWhoDidIt) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeDoes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);

        crow::response resp = Post(endpointHelper, kMerge, Ids(scene.kept, scene.duplicate));

        ASSERT_EQ(resp.code, 200) << resp.body;
        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_EQ(body["moved"].Get<int64_t>(), 2);
        EXPECT_GT(body["merge_id"].Get<int64_t>(), 0);
        EXPECT_EQ(BookingsOf(transaction, scene.kept), 3);
        EXPECT_EQ(BookingsOf(transaction, scene.duplicate), 0);
        EXPECT_EQ(TableHelpers::People(testDb.GetDatabaseHelper())
                      .GetPersonById(transaction, scene.duplicate).at(std::string(DbSchema::kPeopleEmail)),
                  "merged-" + std::to_string(scene.duplicate) + "@merged.invalid");
        KeyValueTable audit = TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                                  .GetMergeOfDuplicate(transaction, scene.duplicate);
        ASSERT_FALSE(audit.empty());
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesKeptPersonId)), std::to_string(scene.kept));
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesMergedByPersonId)), std::to_string(scene.admin));
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesId)),
                  std::to_string(body["merge_id"].Get<int64_t>()));
    });
}

TEST(MergePeopleTest, TheDuplicatesMicrosoftLinkIsShownAsDeletedAndTheMergeDeletesIt) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeDeletesLink", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        TableHelpers::PersonExternalLogins logins(testDb.GetDatabaseHelper());
        logins.AddLink(transaction, scene.duplicate, DbSchema::kExternalProviderMicrosoft,
                       "tenant.dupe", "dupe@example.com");

        for (const char* url : { kPreview, kMerge }) {
            crow::response resp = Post(endpointHelper, url, Ids(scene.kept, scene.duplicate));

            ASSERT_EQ(resp.code, 200) << url << ": " << resp.body;
            Json::Value body = Json::Value::FromText(resp.body);
            bool sawLinks = false;
            for (const auto& table : body["tables"].GetArray()) {
                if (table["table"].Get<std::string>() == DbSchema::kPersonExternalLoginsTable) {
                    sawLinks = true;
                    EXPECT_EQ(table["action"].Get<std::string>(), "delete") << url;
                    EXPECT_EQ(table["deleted"].Get<int64_t>(), 1) << url;
                    EXPECT_EQ(table["moved"].Get<int64_t>(), 0) << url;
                }
            }
            EXPECT_TRUE(sawLinks) << url;
        }

        EXPECT_EQ(logins.CountForPerson(transaction, scene.kept), 0);
        EXPECT_EQ(logins.CountForPerson(transaction, scene.duplicate), 0);
    });
}

TEST(MergePeopleTest, MergingTheSamePairAgainIsRefused) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAgain", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        ASSERT_EQ(Post(endpointHelper, kMerge, Ids(scene.kept, scene.duplicate)).code, 200);

        crow::response again = Post(endpointHelper, kMerge, Ids(scene.kept, scene.duplicate));

        EXPECT_EQ(again.code, 400);
        EXPECT_THAT(again.body, HasSubstr("already merged"));
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.duplicate, scene.kept)).code, 400);
        EXPECT_EQ(BookingsOf(transaction, scene.kept), 3);
    });
}

// ---- accounts that can't be merged ----

TEST(MergePeopleTest, TheSignedInAdminCannotBeMergedAway) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeOwnAccount", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        auto service = std::make_shared<PersonMergeRulesService>();
        service->rules.RefuseTheSignedInAccountAsDuplicate();
        endpointHelper.GetWebApp().SetService<PersonMergeRulesService>(service);

        crow::response preview = Post(endpointHelper, kPreview, Ids(scene.kept, scene.admin));
        crow::response merge = Post(endpointHelper, kMerge, Ids(scene.kept, scene.admin));

        EXPECT_EQ(preview.code, 400);
        EXPECT_EQ(merge.code, 400);
        EXPECT_THAT(merge.body, HasSubstr("signed in as"));
        // Nothing moved, and the admin can still merge another account.
        EXPECT_TRUE(TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                        .GetMergeOfDuplicate(transaction, scene.admin).empty());
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.admin, scene.duplicate)).code, 200);
    });
}

TEST(MergePeopleTest, AnAccountTheSystemSignsInAsIsRefusedOnEitherSide) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeSystemAccount", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        int64_t robot = TableHelpers::People(testDb.GetDatabaseHelper())
                            .AddPerson(transaction, "robot@system.test", "Robot", "Account", "h");
        auto service = std::make_shared<PersonMergeRulesService>();
        service->rules.RefuseAccountsWithEmailDomain("@system.test");
        endpointHelper.GetWebApp().SetService<PersonMergeRulesService>(service);

        crow::response asDuplicate = Post(endpointHelper, kMerge, Ids(scene.kept, robot));
        crow::response asKept = Post(endpointHelper, kMerge, Ids(robot, scene.duplicate));
        crow::response preview = Post(endpointHelper, kPreview, Ids(scene.kept, robot));

        EXPECT_EQ(asDuplicate.code, 400);
        EXPECT_THAT(asDuplicate.body, HasSubstr("system signs in as"));
        EXPECT_EQ(asKept.code, 400);
        EXPECT_EQ(preview.code, 400);
        EXPECT_EQ(BookingsOf(transaction, scene.duplicate), 2);
        // An ordinary pair still merges.
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.kept, scene.duplicate)).code, 200);
    });
}

TEST(MergePeopleTest, WithNoRefusedDomainNoAccountIsRefusedForItsAddress) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeNoDomain", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        int64_t robot = TableHelpers::People(testDb.GetDatabaseHelper())
                            .AddPerson(transaction, "robot@system.test", "Robot", "Account", "h");

        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.kept, robot)).code, 200);
    });
}

// ---- the application's own rules ----

TEST(MergePeopleTest, AnApplicationsRulesApplyToItsTables) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAppRules", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        auto service = std::make_shared<PersonMergeRulesService>();
        service->rules.DeleteRows("merge_endpoint_bookings");
        endpointHelper.GetWebApp().SetService<PersonMergeRulesService>(service);

        crow::response resp = Post(endpointHelper, kMerge, Ids(scene.kept, scene.duplicate));

        ASSERT_EQ(resp.code, 200) << resp.body;
        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_EQ(body["moved"].Get<int64_t>(), 0);
        EXPECT_EQ(body["deleted"].Get<int64_t>(), 2);
        EXPECT_EQ(BookingsOf(transaction, scene.kept), 1);
        EXPECT_EQ(BookingsOf(transaction, scene.duplicate), 0);
    });
}

// ---- people without a sign-in (VAMP parity Phase 25) ----

TEST(MergePeopleTest, KeepingAPersonWithoutASignInIsRefusedWithTheReason) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeKeepNoSignIn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        const int64_t dependent = TableHelpers::People(testDb.GetDatabaseHelper())
                                      .AddPersonWithoutSignIn(transaction, "Ava", "Williams");

        for (const char* url : { kPreview, kMerge }) {
            crow::response resp = Post(endpointHelper, url, Ids(dependent, scene.duplicate));
            EXPECT_EQ(resp.code, 400) << url;
            EXPECT_THAT(resp.body, HasSubstr("The account to keep can't sign in.")) << url;
        }
        EXPECT_EQ(BookingsOf(transaction, scene.duplicate), 2);

        // The other way round is the way to do it.
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.kept, dependent)).code, 200);
    });
}

TEST(MergePeopleTest, AnApplicationsAfterMergeStepRunsOnMergeOnly) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAppStep", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Scene scene = MakeScene(transaction, testDb, endpointHelper);
        int calls = 0;
        auto service = std::make_shared<PersonMergeRulesService>();
        service->rules.AfterMerge([&calls](Transaction&, int64_t, int64_t) { ++calls; });
        endpointHelper.GetWebApp().SetService<PersonMergeRulesService>(service);

        EXPECT_EQ(Post(endpointHelper, kPreview, Ids(scene.kept, scene.duplicate)).code, 200);
        EXPECT_EQ(calls, 0);
        EXPECT_EQ(Post(endpointHelper, kMerge, Ids(scene.kept, scene.duplicate)).code, 200);
        EXPECT_EQ(calls, 1);
    });
}

// Multi-tenant Phase 12: what the platform's support may not do on a client's site.
TEST(MergePeopleTest, SupportMergesNobody) {
    WithConsole("merge_peopleSupport", [](ConsoleDeployment& server) {
        const int64_t a = (server.SignIn("one", "a@example.com"), server.person);
        const int64_t b = (server.SignIn("one", "b@example.com"), server.person);
        server.OpenAsSupport("one");
        const auto reply = server.Post("one", "manage/merge_people", Ids(a, b));
        EXPECT_EQ(reply.code, 403) << reply.body;
        EXPECT_EQ(reply.Problem(), "support_cannot_change");
    });
}

}  // namespace
}  // namespace Endpoints
