#include "endpoints/admin_assistant_retention.h"

#include <string>

#include <gtest/gtest.h>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/assistant_tables.h"
#include "endpoints/scheduled_job_test_support.h"
#include "sql_util/table_helpers/assistant_conversations.h"

// Helpdesk Phase 2 — POST /api/admin/assistant_retention, over
// Assistant::RunAssistantRetention (assistant_retention_test).
namespace Endpoints {
namespace {

using namespace ScheduledJobTest;

// A conversation nobody has touched since 1970.
int64_t AddOldConversation(Transaction& transaction, TestDatabaseUtil& testDb, int64_t person) {
    TableHelpers::AssistantConversations conversations(testDb.GetDatabaseHelper());
    const int64_t id = conversations.AddConversation(
        transaction, person, DbSchema::kAssistantTierMember, "t", "s");
    conversations.StartTurn(transaction, id, 1);
    return id;
}

TEST(AssistantRetentionRouteTest, NeedsRunScheduledJobs) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionRoutePermission", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t id = AddOldConversation(
            transaction, testDb, SignInAsScheduler(transaction, testDb, helper));

        SignInAs(transaction, testDb, helper, "member@example.com");
        EXPECT_EQ(RunJob(helper, "assistant_retention").code, 403);
        helper.GetCookieManagerTest()->ClearCookies();
        EXPECT_EQ(RunJob(helper, "assistant_retention").code, 401);
        EXPECT_FALSE(TableHelpers::AssistantConversations(testDb.GetDatabaseHelper())
                         .GetConversation(transaction, id).empty());
    });
    Auth::ServerConfig::Shutdown();
}

TEST(AssistantRetentionRouteTest, TheSchedulerDeletesOldConversationsAndARepeatFindsNothing) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionRoute", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t id = AddOldConversation(
            transaction, testDb, SignInAsScheduler(transaction, testDb, helper));

        crow::response first = RunJob(helper, "assistant_retention");
        ASSERT_EQ(first.code, 200) << first.body;
        const Json::Value counts = Json::Value::FromText(first.body);
        EXPECT_EQ(counts["conversations_deleted"].Get<int64_t>(), 1);
        EXPECT_EQ(counts["snapshots_deleted"].Get<int64_t>(), 0);
        EXPECT_EQ(counts["person_usage_deleted"].Get<int64_t>(), 0);
        EXPECT_TRUE(TableHelpers::AssistantConversations(testDb.GetDatabaseHelper())
                        .GetConversation(transaction, id).empty());

        crow::response again = RunJob(helper, "assistant_retention");
        ASSERT_EQ(again.code, 200) << again.body;
        EXPECT_EQ(Json::Value::FromText(again.body)["conversations_deleted"].Get<int64_t>(), 0);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
