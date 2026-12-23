#include "endpoints/assistant_service.h"

#include <memory>
#include <stdexcept>

#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "test/src/util/database_test_helper.h"
#include "endpoints/endpoint_test_helper.h"
#include "util/claude/claude_stand_in.h"

namespace Endpoints {
namespace {

class NoTools : public AssistantToolProvider {
public:
    std::vector<Assistant::AssistantTool> MakeTools(
        Transaction&, const LiveRequestPtr&, const Assistant::AssistantPerson&) override {
        return {};
    }
};

AssistantParts AllParts() {
    return {std::make_shared<NoTools>(),
        std::make_shared<Assistant::AssistantCatalogs>(Assistant::Test::MakeCatalogs()),
        std::make_shared<Assistant::Test::SiteContext>()};
}

TEST(AssistantServiceTest, InstallsNothingWithoutAClient) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantServiceOff", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        WebApp& webApp = helper.GetWebApp();
        InstallAssistant(webApp, {}, nullptr, {});
        EXPECT_EQ(webApp.GetService<Assistant::AssistantWorkerPool>(), nullptr);
    });
}

TEST(AssistantServiceTest, EveryPartIsNeeded) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantServiceParts", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const auto client = std::make_shared<Claude::ScriptedClaude>();
        for (int missing = 0; missing < 3; ++missing) {
            AssistantParts parts = AllParts();
            if (missing == 0) parts.tools = nullptr;
            if (missing == 1) parts.catalogs = nullptr;
            if (missing == 2) parts.context = nullptr;
            EXPECT_THROW(InstallAssistant(helper.GetWebApp(), {}, client, parts), std::invalid_argument);
        }
    });
}

TEST(AssistantServiceTest, TheWebAppStopsItsThreadsWhenItGoes) {
    std::shared_ptr<Assistant::AssistantWorkerPool> pool;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantServiceStop", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        InstallAssistant(
            helper.GetWebApp(), {}, std::make_shared<Claude::ScriptedClaude>(), AllParts());
        pool = helper.GetWebApp().GetService<Assistant::AssistantWorkerPool>();
        ASSERT_TRUE(pool);
        EXPECT_TRUE(pool->TrySubmit([] {}, [] {}));
    });
    EXPECT_FALSE(pool->TrySubmit([] {}, [] {})) << "it was shut down";
}

TEST(AssistantServiceTest, ALiveRequestIsACopy) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantLiveRequest", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        WebApp::AppType::context_t context;
        asio::io_context io;
        crow::request request;
        request.body = "first";
        request.add_header("X-Site", "a");
        request.middleware_context = &context;
        request.io_context = &io;
        const LiveRequest live(helper.GetWebApp(), request);
        request.body = "second";
        request.headers.clear();
        EXPECT_EQ(live.Request().body, "first");
        EXPECT_EQ(live.Request().get_header_value("X-Site"), "a");
        EXPECT_NE(live.Request().middleware_context, nullptr);
        EXPECT_NE(live.Request().middleware_context, request.middleware_context);
        EXPECT_EQ(live.Request().io_context, nullptr) << "nothing may answer through the copy";
        EXPECT_EQ(&live.App(), &helper.GetWebApp());
    });
}

}  // namespace
}  // namespace Endpoints
