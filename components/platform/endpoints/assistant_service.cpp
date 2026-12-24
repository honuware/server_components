#include "endpoints/assistant_service.h"

#include <stdexcept>
#include <utility>

#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "util/claude/claude_prices.h"

namespace Endpoints {

namespace {

using Context = WebApp::AppType::context_t;

// Without a server (a test calling handle_full) a request has no context.
Context ContextOf(const crow::request& request) {
    return request.middleware_context == nullptr
        ? Context{} : *static_cast<const Context*>(request.middleware_context);
}

}  // namespace

LiveRequest::LiveRequest(WebApp& app, const crow::request& request)
    : app_(app), context_(ContextOf(request)), request_(request) {
    if (request_.middleware_context != nullptr) request_.middleware_context = &context_;
    request_.io_context = nullptr;
}

void InstallAssistant(WebApp& webApp, const Claude::ClaudeConfig& config,
    Claude::ClaudeClientPtr client, AssistantParts parts) {
    if (!client) return;
    if (!parts.tools || !parts.catalogs || !parts.context) {
        throw std::invalid_argument("the assistant needs its tools, catalogs and context");
    }
    webApp.SetService<Claude::ClaudeClient>(std::move(client));
    webApp.SetService<Claude::PriceTable>(std::make_shared<Claude::PriceTable>(config.prices));
    webApp.SetService<Claude::Source>(std::make_shared<Claude::Source>(config.source));
    webApp.SetService<AssistantToolProvider>(std::move(parts.tools));
    webApp.SetService<Assistant::AssistantCatalogs>(std::move(parts.catalogs));
    webApp.SetService<Assistant::AssistantContextProvider>(std::move(parts.context));
    webApp.SetService<Assistant::ToolLoading>(
        std::make_shared<Assistant::ToolLoading>(std::move(parts.toolLoading)));
    webApp.SetService<Assistant::AssistantWorkerPool>(
        std::make_shared<Assistant::AssistantWorkerPool>(config.workers, config.queueSize));
}

}  // namespace Endpoints
