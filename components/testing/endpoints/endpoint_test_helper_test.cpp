#include "endpoint_test_helper.h"

#include <gtest/gtest.h>

#include "endpoints/endpoint_auth_helper.h"
#include "business_logic/auth/server_config.h"
#include "test/src/util/database_test_helper.h"

namespace {

// Beta feedback 11.11: the requests that follow SignInAsNewPerson are signed
// in as that person, who is not an admin.
TEST(EndpointTestHelperTest, SignInAsNewPersonSignsTheRequestsIn) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignInAsNewPerson", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        {
            crow::request req;
            crow::response resp;
            EndpointAuthHelper before(endpointHelper.GetWebApp(), req, resp);
            before.Initialize();
            EXPECT_FALSE(before.GetSession().IsLoggedIn());
        }

        int64_t personId =
            endpointHelper.SignInAsNewPerson(transaction, "signed.in@example.com");
        EXPECT_GT(personId, 0);

        crow::request req;
        crow::response resp;
        EndpointAuthHelper after(endpointHelper.GetWebApp(), req, resp);
        after.Initialize();
        ASSERT_TRUE(after.GetSession().IsLoggedIn());
        EXPECT_EQ(after.GetSession().GetPersonId(), personId);
        EXPECT_FALSE(after.GetSession().IsAdmin(transaction));
    });

    Auth::ServerConfig::Shutdown();
}

// A request's transaction that throws is undone alone: what the one before it
// wrote stays, and the test's own transaction still works.
TEST(EndpointTestHelperTest, KeepEachTransactionApartUndoesOnlyTheOneThatFails) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("KeepEachTransactionApart", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.KeepEachTransactionApart();
        crow::request req;
        crow::response resp;
        EndpointAuthHelper request(endpointHelper.GetWebApp(), req, resp);
        request.Initialize();
        auto provider = request.GetTransactionProvider();

        auto addAttempt = [](Transaction& tx, const std::string& kind) {
            tx.RunSqlStatement(
                "INSERT INTO login_attempts (email_lower, ip, attempted_at, success, kind) "
                "VALUES ('a@example.com', '', now_us(), true, $1)", kind);
        };
        provider->RunInTransaction([&](Transaction& tx) { addAttempt(tx, "kept"); });
        EXPECT_ANY_THROW(provider->RunInTransaction([&](Transaction& tx) {
            addAttempt(tx, "undone");
            tx.RunSqlStatement("SELECT * FROM no_such_table");
        }));

        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT string_agg(kind, ',') FROM login_attempts"), "kept");
    });

    Auth::ServerConfig::Shutdown();
}

}  // namespace
