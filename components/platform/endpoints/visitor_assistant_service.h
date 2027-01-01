#pragma once

#include <functional>
#include <memory>
#include <string>

#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/visitor/assistant_visitor_prompt.h"
#include "endpoints/assistant_service.h"
#include "endpoints/web_app.h"
#include "util/claude/claude_config.h"

namespace Endpoints {

// Helpdesk Phase 12: what the application supplies for people who aren't signed
// in. A list of its own rather than a mark on everybody else's, so nothing
// becomes a visitor's by being left out of a check. Everything here is public:
// a visitor's tools run signed out, through the endpoints that answer anybody.
struct VisitorAssistantParts {
    // Reads only, none with a permission: the studio's details, classes, times,
    // events, services and their openings, memberships, the blog. MakeTools gets a
    // person with no name, no permissions and an id that is nobody's, and a
    // LiveRequest that isn't signed in.
    std::shared_ptr<AssistantToolProvider> tools;
    // The pages anybody may open, and handOffForm if there is one: no other form.
    std::shared_ptr<Assistant::AssistantCatalogs> catalogs;
    // The second system block: published facts and the site map of `catalogs`.
    // Never what the studio wrote for its members or staff.
    std::function<std::string(const Assistant::AssistantContextProvider::Studio&)> knowledge;
    // The form that takes a question the helpdesk isn't sure of, such as the
    // contact form. It fills in the question, and the visitor sends it. Empty: it
    // gives the studio's contact details.
    std::string handOffForm;
    // What visitors' helpdesks are told that is the same at every studio, when
    // `knowledge` has only this one's facts (AssistantContextProvider::SharedText).
    // Not needed.
    std::function<std::string()> sharedKnowledge;
};

// What the /api/visitor_assistant routes use, from WebApp::GetService.
struct VisitorAssistant {
    VisitorAssistantParts parts;
    Assistant::VisitorHandOff handOff;
    Claude::Source source = Claude::Source::Off;
};

// Call it once at start-up, after InstallAssistant, whose model, threads and
// studio it uses. Without them, or without this call, the visitors' routes say
// the helpdesk isn't available, whatever the studio has switched on. Throws
// std::invalid_argument when a part is missing, and std::logic_error when the
// catalogs hold what no visitor may have.
void InstallVisitorAssistant(
    WebApp& webApp, const Claude::ClaudeConfig& config, VisitorAssistantParts parts);

}  // namespace Endpoints
