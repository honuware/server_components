#include <gtest/gtest.h>

#include <chrono>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/auth/cookie_manager.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "endpoints/assistant_service.h"
#include "endpoints/web_app.h"
#include "scheduler/api_client.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "test/src/util/global_database_test_support.h"
#include "util/claude/claude_stand_in.h"
#include "util/http/http_client.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

using namespace std::chrono_literals;

constexpr std::string_view kDatabase = "test_honuware_assistant";
constexpr auto kModelTakes = 5s;

// A model that takes its time.
class SlowClaude : public Claude::ScriptedClaude {
public:
    Claude::SendResult Send(const Claude::MessagesRequest& request) override {
        asked.release();
        std::this_thread::sleep_for(kModelTakes);
        return ScriptedClaude::Send(request);
    }
    std::counting_semaphore<> asked{0};
};

class NoTools : public AssistantToolProvider {
public:
    std::vector<Assistant::AssistantTool> MakeTools(
        Transaction&, const LiveRequestPtr&, const Assistant::AssistantPerson&) override {
        return {};
    }
};

// A live server with one thread for its connections and ONE database connection,
// on a scratch database: a turn that held either while the model answers would
// stop the whole site. (Committed rows, so not a test transaction: see
// concurrent_session_requests_test.cpp.)
TEST(AssistantLiveServerTest, ASlowAnswerDelaysNobodyElse) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper database = support.EnsureNamedDatabase(kDatabase, support.GetDatabaseInfo());
    auto connections = std::make_shared<PooledTransactionProvider>(
        database.GetDatabaseName(), /*maxConnections=*/1);
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    const std::string email = "assistant_live@example.com";
    connections->RunInTransaction([&](Transaction& transaction) {
        secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
            std::to_string(15LL * 60LL * 1000000LL));
        secrets->AddSecret(transaction, Secrets::kAuthDeviceTokenMaxDurationInMicros,
            std::to_string(7LL * 24LL * 60LL * 60LL * 1000000LL));
        secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "example.test");
        secrets->AddSecret(transaction, Secrets::kAssistantEnabledForMembers, "true");
        Auth::PersonInfo info{email, "Live", "Person"};
        Auth::PersonHelper(database).CreateFullyValidatedUser(transaction, info, "MyPassword!");
    });

    auto claude = std::make_shared<SlowClaude>();
    claude->QueueText("Hello.");
    Http::HttpResponse withoutToken;
    Http::HttpResponse answer;
    std::vector<int> others;
    std::chrono::steady_clock::duration slowestOther{};
    bool loggedIn = false;
    bool asked = false;
    bool answeredEarly = true;
    {
        WebApp webApp(database, database.GetDatabaseName(), support.GetDatabaseInfo(), secrets,
            Mail::Test::MakeTestMailHelper(), connections, Auth::MakeCookieManagerFactory());
        InstallAssistant(webApp, {}, claude,
            {std::make_shared<NoTools>(),
                std::make_shared<Assistant::AssistantCatalogs>(Assistant::Test::MakeCatalogs()),
                std::make_shared<Assistant::Test::SiteContext>()});
        RoutingBase::AddRoutes(webApp);
        auto& app = webApp.GetApp();
        std::future<void> served = app.bindaddr("127.0.0.1").port(0).concurrency(2).run_async();
        app.wait_for_server_start();
        struct StopOnExit {
            std::function<void()> stop;
            ~StopOnExit() { stop(); }
        } stopOnExit{[&] { app.stop(); served.wait(); }};
        const std::string url = "http://127.0.0.1:" + std::to_string(app.port());

        Scheduler::ApiClient client(Http::MakeHttpClient(), url);
        loggedIn = client.Login(email, "MyPassword!");
        ThreadPool::Shutdown();
        const std::string csrf = client.GetCookieValue("csrft");
        const std::string cookies =
            "session_token=" + client.GetCookieValue("session_token") + "; csrft=" + csrf;
        const auto send = [=](const std::string& method, const std::string& path,
                              const std::string& body, const std::string& token) {
            Http::HttpRequest request;
            request.url = url + path;
            request.method = method;
            request.body = body;
            request.timeoutMilliseconds = 20'000;
            request.headers["Cookie"] = cookies;
            if (method == "POST") {
                request.headers["Content-Type"] = "application/json";
                if (!token.empty()) request.headers["X-CSRF-Token"] = token;
            }
            return Http::MakeHttpClient()->Execute(request);
        };
        withoutToken = send("POST", "/api/assistant/conversations", "{}", "");
        send("POST", "/api/assistant/notice",
            R"({"version":)" + std::to_string(Assistant::NoticeVersion(Claude::Source::Off)) + "}", csrf);
        const Json::Value conversation = Json::Value::FromText(
            send("POST", "/api/assistant/conversations", "{}", csrf).body);
        const std::string path = "/api/assistant/conversations/"
            + std::to_string(conversation["conversation_id"].Get<int64_t>()) + "/messages";
        std::future<Http::HttpResponse> turn = std::async(
            std::launch::async, [=] { return send("POST", path, R"({"text":"Hi"})", csrf); });
        asked = claude->asked.try_acquire_for(10s);
        for (int i = 0; i < 5; ++i) {
            const auto start = std::chrono::steady_clock::now();
            others.push_back(send("GET", "/api/me", "", "").statusCode);
            slowestOther = std::max(slowestOther, std::chrono::steady_clock::now() - start);
        }
        answeredEarly = turn.wait_for(0s) == std::future_status::ready;
        answer = turn.get();
        ThreadPool::Shutdown();
    }
    Auth::ServerConfig::Shutdown();

    ASSERT_TRUE(loggedIn);
    EXPECT_EQ(withoutToken.statusCode, 403) << "a POST needs its CSRF token";
    EXPECT_TRUE(asked);
    EXPECT_FALSE(answeredEarly) << "the others were asked while the model was still answering";
    EXPECT_EQ(others, std::vector<int>(5, 200));
    EXPECT_LT(slowestOther, 2s);
    EXPECT_EQ(answer.statusCode, 200) << answer.body;
    EXPECT_NE(answer.body.find("Hello."), std::string::npos) << answer.body;
}

}  // namespace
}  // namespace Endpoints
