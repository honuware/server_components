#pragma once

#include <memory>
#include <string>
#include <vector>

#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_tool.h"

namespace Assistant {

// Which page the browser is on as far as this turn goes: where the person was
// when they wrote, then wherever page_open last sent them.
struct PageState {
    std::string route;  // empty when it isn't one of the catalog's
};

// The four tools that act in the person's browser: page_open, page_fill_form,
// page_point_to and page_show_choices. Each checks what it's asked against
// `mine` (the catalogs already narrowed to the person, AssistantCatalogs::For),
// so the browser is only ever sent somewhere they may go. One with nothing to
// offer (no routes, forms or anchors) is left out. page_open says in words which
// pages need an id and which tool gives it (NeedsText), and says it again when it
// refuses one opened without it. The tools' names, schemas
// and descriptions depend only on `mine`, never on `page`.
//
// What the browser gets:
//   {"type":"open_page","route":..,"path":..,"state":{..}}
//   {"type":"fill_form","form":..,"route":..,"values":{field: text}}
//   {"type":"point_to","anchor":..}
//   {"type":"show_choices","choices":[..]}
std::vector<AssistantTool> MakePageTools(
    const AssistantCatalogs& mine, std::shared_ptr<PageState> page);

}  // namespace Assistant
