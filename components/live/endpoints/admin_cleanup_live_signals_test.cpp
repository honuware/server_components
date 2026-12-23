#include "endpoints/admin_cleanup_live_signals.h"

#include <string>

#include <gtest/gtest.h>

#include "db_schema/permissions.h"
#include "endpoints/live_endpoint_test_support.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace {

using namespace LiveTest;

constexpr const char* kJob = "/api/admin/cleanup_live_signals";

void SetAge(Transaction& transaction, const std::string& body, int minutes) {
    transaction.RunSqlStatement(
        "UPDATE live_signals SET created_at = now_us() - $1::bigint WHERE body = $2",
        std::to_string(minutes * 60LL * 1000000), body);
}

// A guest and the host who both close their pages say no goodbye, and nobody uses the
// mailbox after them. The job alone has to clear what they left.
TEST(AdminCleanupLiveSignalsTest, ClearsWhatNobodyComesBackFor) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CleanupLiveSignals", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t session = AddSession(transaction, testDb, "One");
        const SignedIn guest = SignInAsMember(endpointHelper, transaction, "ana@example.com");
        AddParticipant(transaction, testDb, session, guest.personId, "on_stage");
        for (const std::string& body : { "offer", "candidate", "new" }) {
            ASSERT_EQ(Post(endpointHelper, "/api/live_signal", IdBody("session_id", session,
                R"(,"as":"guest","to":"host","kind":"candidate","body":")" + body + "\"")).code, 200);
        }
        SetAge(transaction, "offer", 60);
        // Not ten minutes old yet, but it would be before a late run came round again.
        SetAge(transaction, "candidate", 9);

        const SignedIn scheduler = SignInAsMember(endpointHelper, transaction, "scheduler@example.com");
        endpointHelper.GrantPermissionToPerson(
            transaction, scheduler.personId, DbSchema::kPermissionRunScheduledJobs);
        const crow::response first = Post(endpointHelper, kJob, "");
        ASSERT_EQ(first.code, 200) << first.body;
        EXPECT_EQ(Parse(first)["live_signals_deleted"].Get<int64_t>(), 2);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 1);
        EXPECT_EQ(CountRows(transaction, "live_signals WHERE body = 'new'"), 1);

        const crow::response again = Post(endpointHelper, kJob, "");
        ASSERT_EQ(again.code, 200) << again.body;
        EXPECT_EQ(Parse(again)["live_signals_deleted"].Get<int64_t>(), 0);
    });
}

TEST(AdminCleanupLiveSignalsTest, OnlyForWhoeverRunsTheScheduledJobs) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CleanupLiveSignalsWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        EXPECT_EQ(Post(endpointHelper, kJob, "").code, 401);
        // Managing the sessions isn't enough.
        SignInAsHost(endpointHelper, transaction, "host@example.com");
        EXPECT_EQ(Post(endpointHelper, kJob, "").code, 403);
    });
}

}  // namespace
