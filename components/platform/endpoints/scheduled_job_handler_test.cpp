#include "endpoints/scheduled_job_handler.h"

#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/scheduled_jobs/platform_jobs.h"
#include "db_schema/permissions.h"
#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/scheduled_job_test_support.h"
#include "test/src/util/test_transaction_provider.h"

// H13 — the gate every scheduled job shares, checked across the framework's
// five routes. Each job's own file tests its counts.
namespace Endpoints {
namespace {

using namespace ScheduledJobTest;

TEST(ScheduledJobHandlerTest, EveryJobIs401SignedOutAnd403WithoutThePermission) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EveryJobIs401SignedOutAnd403", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        for (std::string_view job : PlatformJobs::PlatformJobNames()) {
            EXPECT_EQ(RunJob(helper, job).code, 401) << job;
        }

        // The permission exists (the scheduler holds it); this member doesn't.
        SignInAsScheduler(transaction, testDb, helper);
        SignInAs(transaction, testDb, helper, "member@example.com");
        for (std::string_view job : PlatformJobs::PlatformJobNames()) {
            EXPECT_EQ(RunJob(helper, job).code, 403) << job;
        }
    });
    Auth::ServerConfig::Shutdown();
}

// Every route is registered (anchored in RegisterFrameworkEndpoints) and
// answers the service account, even with nothing to do.
TEST(ScheduledJobHandlerTest, EveryJobAnswersTheSchedulerOnAnEmptyDatabase) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EveryJobAnswersTheScheduler", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsScheduler(transaction, testDb, helper);
        for (std::string_view job : PlatformJobs::PlatformJobNames()) {
            crow::response resp = RunJob(helper, job);
            EXPECT_EQ(resp.code, 200) << job << ": " << resp.body;
            EXPECT_EQ(resp.get_header_value("Content-Type"), "application/json") << job;
        }
    });
    Auth::ServerConfig::Shutdown();
}

// Administrator holds run_scheduled_jobs too (the framework seed), so a job
// can be run by hand: anyone holding the permission can.
TEST(ScheduledJobHandlerTest, AnyoneHoldingThePermissionCanRunAJobByHand) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AnyoneHoldingThePermission", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        int64_t adminId = SignInAs(transaction, testDb, helper, "admin@example.com");
        helper.GrantPermissionToPerson(transaction, adminId, DbSchema::kPermissionRunScheduledJobs);

        crow::response resp = RunJob(helper, PlatformJobs::kJobCleanupIdempotencyKeys);
        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(Json::Value::FromText(resp.body)["idempotency_keys_deleted"].Get<int64_t>(), 0);
    });
    Auth::ServerConfig::Shutdown();
}

// H14 -- PostScheduledJobWithDatabase, the handler for a job that must not run
// inside one transaction (CommunityFinder EV6's feed import, its OQ10).

constexpr std::string_view kNetworkJob = "test_network_job";
constexpr std::string_view kThrowingJob = "test_throwing_job";

// A provider wrapping the test's own, which counts the transactions it has
// open and the ones it has finished, so a test can see what was open when.
class WatchedTransactionProvider : public TransactionProvider {
public:
    explicit WatchedTransactionProvider(TransactionProviderPtr inner) : inner_(std::move(inner)) {}

    void RunInTransaction(TransactionProvider::DatabaseFunc databaseFunc) override {
        ++open_;
        try {
            inner_->RunInTransaction(databaseFunc);
        } catch (...) {
            --open_;
            throw;
        }
        --open_;
        ++finished_;
    }

    int Open() const { return open_; }
    int Finished() const { return finished_; }

private:
    TransactionProviderPtr inner_;
    int open_ = 0;
    int finished_ = 0;
};

// What the test runner saw. The runner is a plain function pointer, so it
// reports through this rather than a capture. Reset at the top of each test.
struct RunnerObservations {
    int calls = 0;
    int openAtStart = -1;
    int finishedAtStart = -1;
    int openInsideItsOwnTransaction = -1;
};
RunnerObservations g_observed;

std::optional<Json::Value> TestDatabaseJobRunner(
    TransactionProvider& transactionProvider, DatabaseHelper, Secrets::SecretsHelper&,
    const ::Mail::MailHelperPtr&, std::string_view jobName) {
    if (jobName == kThrowingJob) {
        throw std::runtime_error("the feed host hung up");
    }
    if (jobName != kNetworkJob) {
        return std::nullopt;
    }
    ++g_observed.calls;
    // A test always passes a WatchedTransactionProvider; through the endpoint
    // route it's the plain test provider, and there is nothing to watch.
    auto* watched = dynamic_cast<WatchedTransactionProvider*>(&transactionProvider);
    if (watched != nullptr) {
        g_observed.openAtStart = watched->Open();
        g_observed.finishedAtStart = watched->Finished();
    }
    int64_t one = 0;
    transactionProvider.RunInTransaction([&](Transaction& transaction) {
        if (watched != nullptr) {
            g_observed.openInsideItsOwnTransaction = watched->Open();
        }
        one = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT 1"));
    });
    return Json::Value(Json::JsonObject{ { "sources_run", one } });
}

Json::Value PostTestNetworkJob(EndpointAuthHelper& endpointAuthHelper, const crow::request&,
                               crow::response& resp) {
    return PostScheduledJobWithDatabase(endpointAuthHelper, resp, kNetworkJob,
                                        &TestDatabaseJobRunner);
}

Json::Value PostTestThrowingJob(EndpointAuthHelper& endpointAuthHelper, const crow::request&,
                                crow::response& resp) {
    return PostScheduledJobWithDatabase(endpointAuthHelper, resp, kThrowingJob,
                                        &TestDatabaseJobRunner);
}

// RAII capture of std::cout, where LogInfo() writes until logging is
// initialized (as in a test run).
class StdoutCapture {
public:
    StdoutCapture() : original_(std::cout.rdbuf(buffer_.rdbuf())) {}
    ~StdoutCapture() { std::cout.rdbuf(original_); }
    StdoutCapture(const StdoutCapture&) = delete;
    StdoutCapture& operator=(const StdoutCapture&) = delete;
    std::string str() const { return buffer_.str(); }

private:
    std::stringstream buffer_;
    std::streambuf* original_;
};

TEST(ScheduledJobHandlerTest, ADatabaseJobRunsWithNoTransactionOpen) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    g_observed = {};
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ADatabaseJobRunsWithNoTransactionOpen", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsScheduler(transaction, testDb, helper);

        crow::request req;
        crow::response resp;
        EndpointAuthHelper endpointAuthHelper(helper.GetWebApp(), req, resp);
        endpointAuthHelper.Initialize();
        WatchedTransactionProvider watched(MakeTestTransactionProvider(transaction));

        Json::Value counts = PostScheduledJobWithDatabase(
            endpointAuthHelper, watched, resp, kNetworkJob, &TestDatabaseJobRunner);

        EXPECT_EQ(resp.code, 200);
        EXPECT_EQ(counts["sources_run"].Get<int64_t>(), 1);
        EXPECT_EQ(g_observed.calls, 1);
        // The gate's transaction had finished before the job started...
        EXPECT_EQ(g_observed.openAtStart, 0);
        EXPECT_GE(g_observed.finishedAtStart, 1);
        // ...and the job's own short transaction was the only one open.
        EXPECT_EQ(g_observed.openInsideItsOwnTransaction, 1);
        EXPECT_EQ(watched.Open(), 0);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(ScheduledJobHandlerTest, ADatabaseJobIs401SignedOutAnd403WithoutThePermission) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    g_observed = {};
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ADatabaseJobIs401And403", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        auto run = [&]() {
            crow::request req;
            crow::response resp;
            EndpointAuthHelper endpointAuthHelper(helper.GetWebApp(), req, resp);
            endpointAuthHelper.Initialize();
            WatchedTransactionProvider watched(MakeTestTransactionProvider(transaction));
            PostScheduledJobWithDatabase(endpointAuthHelper, watched, resp, kNetworkJob,
                                         &TestDatabaseJobRunner);
            return resp.code;
        };

        EXPECT_EQ(run(), 401);

        // The permission exists (the scheduler holds it); this member doesn't.
        SignInAsScheduler(transaction, testDb, helper);
        SignInAs(transaction, testDb, helper, "member@example.com");
        EXPECT_EQ(run(), 403);

        // Refused both times before the job could start.
        EXPECT_EQ(g_observed.calls, 0);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(ScheduledJobHandlerTest, ADatabaseJobWithAnUnknownNameIs500) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ADatabaseJobWithAnUnknownName", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsScheduler(transaction, testDb, helper);

        crow::request req;
        crow::response resp;
        EndpointAuthHelper endpointAuthHelper(helper.GetWebApp(), req, resp);
        endpointAuthHelper.Initialize();
        PostScheduledJobWithDatabase(endpointAuthHelper, resp, "no_such_job",
                                     &TestDatabaseJobRunner);
        // The body is InternalError's generic message; the name goes to the log.
        EXPECT_EQ(resp.code, 500);
    });
    Auth::ServerConfig::Shutdown();
}

// Through the route handler every job TU uses: the counts are the JSON body and
// reach the server log in the same line PostScheduledJob's jobs write.
TEST(ScheduledJobHandlerTest, ADatabaseJobAnswersJsonAndLogsItsCounts) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ADatabaseJobAnswersJsonAndLogs", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsScheduler(transaction, testDb, helper);

        crow::request req;
        req.method = crow::HTTPMethod::Post;
        req.url = "/api/admin/test_network_job";
        crow::response resp;
        std::string logged;
        {
            StdoutCapture capture;
            HandleScheduledJobPost(&helper.GetWebApp(), req, resp, &PostTestNetworkJob);
            logged = capture.str();
        }

        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "application/json");
        EXPECT_EQ(Json::Value::FromText(resp.body)["sources_run"].Get<int64_t>(), 1);
        EXPECT_NE(logged.find("[scheduled_job] event=job_ran path=/api/admin/test_network_job "
                              "result=" + resp.body),
                  std::string::npos)
            << "logged: " << logged;
    });
    Auth::ServerConfig::Shutdown();
}

TEST(ScheduledJobHandlerTest, ADatabaseJobThatThrowsIs500AndLogsNoCounts) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ADatabaseJobThatThrows", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsScheduler(transaction, testDb, helper);

        crow::request req;
        req.method = crow::HTTPMethod::Post;
        req.url = "/api/admin/test_throwing_job";
        crow::response resp;
        std::string logged;
        {
            StdoutCapture capture;
            HandleScheduledJobPost(&helper.GetWebApp(), req, resp, &PostTestThrowingJob);
            logged = capture.str();
        }

        EXPECT_EQ(resp.code, 500);
        EXPECT_EQ(logged.find("event=job_ran"), std::string::npos) << "logged: " << logged;
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
