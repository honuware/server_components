#pragma once

#include <memory>
#include <vector>

#include <crow.h>

#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/engine/assistant_tool.h"
#include "endpoints/web_app.h"
#include "util/claude/claude_client.h"
#include "util/claude/claude_config.h"

namespace Endpoints {

// The request a turn answers, copied so it stays as it was after the handler has
// returned. A tool acts as the person with it, through the same endpoint
// function the website calls:
//
//   crow::response scratch;
//   EndpointAuthHelper helper(live->App(), live->Request(), scratch);
//   helper.Initialize();
//   GetMyBookings(helper, live->Request(), scratch);
//
// so the endpoint's own checks run again on every call.
class LiveRequest {
public:
    LiveRequest(WebApp& app, const crow::request& request);
    LiveRequest(const LiveRequest&) = delete;
    LiveRequest& operator=(const LiveRequest&) = delete;

    WebApp& App() const { return app_; }
    const crow::request& Request() const { return request_; }

private:
    WebApp& app_;
    WebApp::AppType::context_t context_;  // the request's cookies are read from it
    crow::request request_;
};

using LiveRequestPtr = std::shared_ptr<const LiveRequest>;

// The application's own tools, besides the platform's page tools.
class AssistantToolProvider {
public:
    virtual ~AssistantToolProvider() = default;

    // Every tool the site has, narrowed to what `person` may choose from (such
    // as the values of an enum); ones they lack the permissions for are dropped
    // afterwards. Must come out the same for the same person and data: a changed
    // list starts a new conversation. `transaction` is only for making them; a
    // tool that runs opens its own.
    virtual std::vector<Assistant::AssistantTool> MakeTools(Transaction& transaction,
        const LiveRequestPtr& live, const Assistant::AssistantPerson& person) = 0;

protected:
    AssistantToolProvider() = default;
    AssistantToolProvider(const AssistantToolProvider&) = delete;
    AssistantToolProvider& operator=(const AssistantToolProvider&) = delete;
};

// What the application supplies. The first three are needed.
struct AssistantParts {
    std::shared_ptr<AssistantToolProvider> tools;
    std::shared_ptr<Assistant::AssistantCatalogs> catalogs;
    Assistant::AssistantContextProviderPtr context;
    // Which tools Claude always reads, and past how many of a person's tools the
    // rest are left for it to search for. As it is, nothing is deferred, and the
    // requests are what they were. A source without tool search gets every tool
    // loaded whatever this says. For studios with assistant_pick_tools on, it says
    // which area each tool is in, and how many tools need no picking.
    Assistant::ToolLoading toolLoading;
};

// Registers what the /api/assistant routes need with WebApp::SetService: the
// client, its prices, where it sends messages, the turns' threads and the
// application's parts. Call it once at start-up. With no client
// (HONUWARE_ASSISTANT_SOURCE=off) it does nothing, and the routes say the
// assistant isn't available, as they do in a program that never calls it:
//
//   auto config = Claude::ClaudeConfig::FromEnvironment();
//   Endpoints::InstallAssistant(webApp, config, Claude::MakeClaudeClient(config), parts);
void InstallAssistant(WebApp& webApp, const Claude::ClaudeConfig& config,
    Claude::ClaudeClientPtr client, AssistantParts parts);

}  // namespace Endpoints
