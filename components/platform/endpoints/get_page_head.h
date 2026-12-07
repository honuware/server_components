#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// Beta feedback 13.1 — `GET /api/page_head?path=/classes/12`.
//
// The title, description, picture and address the served page carries for
// `path` (the page route's head, built by the same LookUpPageHead), as JSON.
// The UI asks for it on every page change and sets the tab's title and the
// page's tags from it, so a search engine that runs the page reads exactly
// what the served HTML said.
//
// Public, and reads no session (InitializeTenantOnly), like the page route.
// Not cached on the server, so a renamed class is named right on the next page
// change; the browser revalidates (`no-cache` plus an ETag).
//
// `path` must start with "/" and be a page address (not under /api/); its
// query string is ignored, and `/index.html` is the home page. Otherwise 400.
Json::Value GetPageHead(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
