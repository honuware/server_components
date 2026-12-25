#pragma once

#include <string>
#include <string_view>

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

// What the console's and support's routes share.
namespace Endpoints {

// 200 with the body, never kept by a cache.
crow::response ConsoleJson(Json::JsonObject body);

// A problem with a "code" for the page, and anything else it needs.
crow::response ConsoleProblem(int status, std::string_view detail, const char* code,
    Json::JsonObject more = {});

// A member of the request's JSON body, as text the database takes whatever was
// sent. Empty when it's missing or isn't text, or the body isn't a JSON object of
// up to 64 KB.
std::string ConsoleBodyText(const crow::request& req, std::string_view key);

// Initializes the helper, answers, and turns an exception into a 500.
void HandleConsoleRoute(WebApp* webApp, const crow::request& req, crow::response& resp,
    void (*answer)(EndpointAuthHelper&, const crow::request&, crow::response&));

}  // namespace Endpoints
