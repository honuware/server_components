#include "endpoints/visitor_assistant_service.h"

#include <stdexcept>
#include <utility>

#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "business_logic/assistant/visitor/assistant_visitor_tools.h"

namespace Endpoints {

void InstallVisitorAssistant(
    WebApp& webApp, const Claude::ClaudeConfig& config, VisitorAssistantParts parts) {
    if (!webApp.GetService<Assistant::AssistantWorkerPool>()) return;
    if (!parts.tools || !parts.catalogs || !parts.knowledge) {
        throw std::invalid_argument(
            "the visitors' assistant needs its tools, catalogs and knowledge");
    }
    auto visitors = std::make_shared<VisitorAssistant>();
    visitors->source = config.source;
    visitors->handOff.form = parts.handOffForm;
    if (const Assistant::CatalogForm* form = parts.catalogs->FindForm(parts.handOffForm)) {
        visitors->handOff.route = form->route;
    }
    Assistant::RequireVisitorCatalogs(*parts.catalogs, visitors->handOff);
    visitors->parts = std::move(parts);
    webApp.SetService<VisitorAssistant>(std::move(visitors));
}

}  // namespace Endpoints
