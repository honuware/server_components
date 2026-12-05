#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

#include "endpoints/web_app.h"
#include "business_logic/auth/cookie_manager.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "scheduler/api_client.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "util/http/http_client.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"
#include "test/src/util/global_database_test_support.h"

namespace Endpoints {
namespace {

constexpr std::string_view kConcurrencyDatabase = "test_honuware_concurrency";
constexpr int kRequestsPerThread = 10;

struct Outcome {
    std::vector<int> statusCodes;
    std::vector<std::string> emails;
    std::vector<std::string> errors;  // what threw, per request ("" when nothing)
};

// Stops the live server however the test leaves its scope. Without it, an
// exception from a request thread (rethrown by future::get) skips app.stop(),
// and run_async's future then waits forever in its destructor: the suite
// hangs instead of failing.
template <class App>
struct StopServerOnExit {
    App& app;
    std::future<void>& serverDone;
    ~StopServerOnExit() {
        app.stop();
        serverDone.wait();
    }
};

// Beta feedback 9.6 — the browser now sends up to four requests at once, and a
// site's pool holds more than one connection. This checks what the old
// one-at-a-time browser rule was protecting: two requests from ONE signed-in
// session, running at the same moment on a pool of 2, both answer as that
// person.
//
// A live server over a REAL pool, on a scratch database whose rows are
// committed: a test transaction is one connection and can't be shared by two
// pooled ones. The database is dropped and created fresh on each run
// (GlobalDatabaseTestSupport::EnsureNamedDatabase), so committing is safe.
TEST(ConcurrentSessionRequestsTest, TwoRequestsFromOneSessionRunSideBySide) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper databaseHelper =
        support.EnsureNamedDatabase(kConcurrencyDatabase, support.GetDatabaseInfo());
    auto pool = std::make_shared<PooledTransactionProvider>(
        databaseHelper.GetDatabaseName(), /*maxConnections=*/2);

    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    const std::string email = "concurrent_session@example.com";
    pool->RunInTransaction([&](Transaction& transaction) {
        secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
            std::to_string(15LL * 60LL * 1000000LL));
        secrets->AddSecret(transaction, Secrets::kAuthDeviceTokenMaxDurationInMicros,
            std::to_string(7LL * 24LL * 60LL * 60LL * 1000000LL));
        secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "example.test");
        Auth::PersonHelper personHelper(databaseHelper);
        Auth::PersonInfo info{ email, "Concurrent", "Session" };
        personHelper.CreateFullyValidatedUser(transaction, info, "MyPassword!");
    });

    WebApp webApp(
        databaseHelper,
        databaseHelper.GetDatabaseName(),
        support.GetDatabaseInfo(),
        secrets,
        Mail::Test::MakeTestMailHelper(),
        pool,
        Auth::MakeCookieManagerFactory());
    RoutingBase::AddRoutes(webApp);

    auto& app = webApp.GetApp();
    std::future<void> serverDone = app.bindaddr("127.0.0.1").port(0).run_async();
    app.wait_for_server_start();
    const std::uint16_t port = app.port();
    const std::string baseUrl = "http://127.0.0.1:" + std::to_string(port);

    bool loggedIn = false;
    Outcome userInfoOutcome;
    Outcome meOutcome;
    {  // the server runs until the end of this block, however it is left
    StopServerOnExit<std::remove_reference_t<decltype(app)>> stopServer{app, serverDone};
    if (port != 0) {
        Scheduler::ApiClient client(Http::MakeHttpClient(), baseUrl);
        loggedIn = client.Login(email, "MyPassword!");
        ThreadPool::Shutdown();
        const std::string session = client.GetCookieValue("session_token");
        const std::string csrf = client.GetCookieValue("csrft");
        const std::string cookies = "session_token=" + session + "; csrft=" + csrf;

        // Both threads wait here, so their first requests leave together.
        std::atomic<int> ready{0};
        auto run = [&](const std::string& method, const std::string& path) {
            Http::HttpClientPtr http = Http::MakeHttpClient();
            ready.fetch_add(1);
            while (ready.load() < 2) {
            }
            Outcome outcome;
            for (int i = 0; i < kRequestsPerThread; ++i) {
                Http::HttpRequest request;
                request.url = baseUrl + path;
                request.method = method;
                request.headers["Cookie"] = cookies;
                if (method == "POST") {
                    request.body = "{}";
                    request.headers["Content-Type"] = "application/json";
                    request.headers["X-CSRF-Token"] = csrf;
                }
                int statusCode = -1;
                std::string answeredEmail;
                std::string error;
                try {
                    Http::HttpResponse response = http->Execute(request);
                    statusCode = response.statusCode;
                    if (statusCode == 200 && method == "POST") {
                        Json::Value body = Json::Value::FromText(response.body);
                        const Json::Value* field = nullptr;
                        if (body.HasChild("email", &field) && field->Is<std::string>()) {
                            answeredEmail = field->Get<std::string>();
                        }
                    }
                } catch (const std::exception& e) {
                    error = e.what();
                } catch (...) {
                    error = "unknown exception";
                }
                outcome.statusCodes.push_back(statusCode);
                outcome.emails.push_back(answeredEmail);
                outcome.errors.push_back(error);
            }
            return outcome;
        };
        std::future<Outcome> userInfo =
            std::async(std::launch::async, run, "POST", "/api/get_user_info");
        std::future<Outcome> me = std::async(std::launch::async, run, "GET", "/api/me");
        userInfoOutcome = userInfo.get();
        meOutcome = me.get();
        ThreadPool::Shutdown();
    }
    }
    Auth::ServerConfig::Shutdown();

    ASSERT_NE(port, 0) << "server did not report a bound port";
    ASSERT_TRUE(loggedIn);
    ASSERT_EQ(userInfoOutcome.statusCodes.size(), static_cast<size_t>(kRequestsPerThread));
    ASSERT_EQ(meOutcome.statusCodes.size(), static_cast<size_t>(kRequestsPerThread));
    for (int i = 0; i < kRequestsPerThread; ++i) {
        EXPECT_EQ(userInfoOutcome.statusCodes[i], 200)
            << "get_user_info #" << i << " " << userInfoOutcome.errors[i];
        EXPECT_EQ(userInfoOutcome.emails[i], email) << "get_user_info #" << i;
        EXPECT_EQ(meOutcome.statusCodes[i], 200) << "me #" << i << " " << meOutcome.errors[i];
    }
    // The pool really was two connections, and never more.
    EXPECT_LE(pool->GetCreatedConnectionCount(), 2);
}

}  // namespace
}  // namespace Endpoints
