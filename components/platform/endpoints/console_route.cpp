#include "endpoints/console_route.h"

#include <utility>

#include "endpoints/endpoint_auth_helper.h"
#include "util/claude/raw_json.h"
#include "util/error_codes.h"
#include "util/error_response.h"

namespace Endpoints {
namespace {

constexpr size_t kLargestBody = 64 * 1024;

std::string_view TypeOf(int status) {
    switch (status) {
        case 403: return ErrorCodes::kNotAuthorized;
        case 503: return ErrorCodes::kServiceUnavailable;
        case 400: return ErrorCodes::kValidationError;
        case 404: return ErrorCodes::kNotFound;
        case 410: return "gone";
        case 429: return ErrorCodes::kTooManyAttempts;
        default: return "conflict";
    }
}

}  // namespace

crow::response ConsoleJson(Json::JsonObject body) {
    crow::response resp(200);
    resp.set_header("Content-Type", "application/json");
    resp.set_header("Cache-Control", "no-store");
    resp.body = Json::Value(std::move(body)).ToString();
    return resp;
}

crow::response ConsoleProblem(
    int status, std::string_view detail, const char* code, Json::JsonObject more) {
    more["code"] = code;
    return ErrorResponse::Create(TypeOf(status), "Not available", status, detail, more);
}

std::string ConsoleBodyText(const crow::request& req, std::string_view key) {
    if (req.body.size() > kLargestBody || !Claude::IsJson(req.body)) return "";
    const auto raw = Claude::RawMember(req.body, key);
    return raw ? Claude::StringFromJson(*raw).value_or("") : "";
}

void HandleConsoleRoute(WebApp* webApp, const crow::request& req, crow::response& resp,
    void (*answer)(EndpointAuthHelper&, const crow::request&, crow::response&)) {
    try {
        EndpointAuthHelper helper(*webApp, req, resp);
        helper.Initialize();
        answer(helper, req, resp);
    } catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

}  // namespace Endpoints
