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

}  // namespace
