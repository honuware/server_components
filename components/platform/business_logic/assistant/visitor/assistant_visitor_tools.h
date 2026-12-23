#pragma once

#include <memory>
#include <vector>

#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_page_tools.h"
#include "business_logic/assistant/engine/assistant_tool.h"
#include "business_logic/assistant/visitor/assistant_visitor_prompt.h"

namespace Assistant {

// Helpdesk Phase 12: what a signed-out visitor's helpdesk can use. The
// application lists it apart from everybody else's, and these two refuse the
// kinds of thing no visitor may have, so one put on the wrong list is found at
// once instead of being offered.

// Throws std::logic_error unless these are a visitor's: at least one page, each
// open to everybody, and no form but `handOff`'s, on its page.
void RequireVisitorCatalogs(const AssistantCatalogs& catalogs, const VisitorHandOff& handOff);

// page_open, page_fill_form when there is a form, then `siteTools`. Throws
// std::logic_error for a site tool that isn't a read, or that needs a
// permission.
std::vector<AssistantTool> MakeVisitorTools(const AssistantCatalogs& catalogs,
    std::shared_ptr<PageState> page, std::vector<AssistantTool> siteTools);

}  // namespace Assistant
