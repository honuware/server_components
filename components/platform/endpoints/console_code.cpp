#include "endpoints/console_code.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/console/operator_code_check.h"
#include "business_logic/tenancy/control_database.h"
#include "endpoints/console_operator.h"
#include "endpoints/console_route.h"
#include "endpoints/endpoint_auth_helper.h"
#include "util/error_response.h"

namespace Endpoints {
namespace {

using Codes = Console::OperatorCodeCheck;

Codes CodesOf(EndpointAuthHelper& helper) {
    return Codes(*helper.GetService<Tenancy::ControlAccess>());
}

Json::Value TimeOrNull(const std::optional<int64_t>& timeUs) {
    return timeUs ? Json::Value(*timeUs) : Json::Value(nullptr);
}

Json::Value ListOf(const std::vector<std::string>& codes) {
    Json::JsonArray list;
    for (const std::string& code : codes) list.push_back(Json::Value(code));
    return Json::Value(std::move(list));
}

crow::response AlreadySetUp() {
    return ConsoleProblem(409, "You've set up an authenticator already.", "console_code_set_up");
}

void AnswerCode(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp,
    bool confirming) {
    const auto person = RequirePlatformAdministrator(helper, resp);
    if (!person) return;
    const std::string code = ConsoleBodyText(req, "code");
    Codes codes = CodesOf(helper);
    const Codes::Answer answer = confirming
        ? codes.Confirm(person->personId, person->sessionToken, code)
        : codes.Check(person->personId, person->sessionToken, code);
    switch (answer.outcome) {
        case Codes::Outcome::Right: {
            Json::JsonObject body{{"open_until_us", answer.openUntilUs}};
            if (confirming) body["recovery_codes"] = ListOf(answer.recoveryCodes);
            resp = ConsoleJson(std::move(body));
            return;
        }
        case Codes::Outcome::Wrong:
            resp = ConsoleProblem(400,
                "That code isn't right. Wait for the next one and try again.",
                "console_code_wrong");
            return;
        case Codes::Outcome::Locked:
            resp = ConsoleProblem(429, "Too many wrong codes. Try again in 15 minutes.",
                "console_code_locked", {{"locked_until_us", TimeOrNull(answer.lockedUntilUs)}});
            return;
        case Codes::Outcome::NotSetUp:
            resp = ConsoleProblem(
                409, "Set up an authenticator first.", "console_code_not_set_up");
            return;
        case Codes::Outcome::AlreadySetUp:
            resp = AlreadySetUp();
            return;
    }
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/platform/console")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &GetConsoleStatus);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/console/start")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostConsoleStart);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/console/confirm")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostConsoleConfirm);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/console/check")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostConsoleCheck);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/console/recovery_codes")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleConsoleRoute(webApp, req, resp, &PostConsoleRecoveryCodes);
                });
    }
} g_setupRouting;

}  // namespace

void GetConsoleStatus(EndpointAuthHelper& helper, const crow::request&, crow::response& resp) {
    const auto person = RequirePlatformAdministrator(helper, resp);
    if (!person) return;
    const Codes::Status status =
        CodesOf(helper).GetStatus(person->personId, person->sessionToken);
    resp = ConsoleJson({
        {"set_up", status.setUp},
        {"open", status.openUntilUs.has_value()},
        {"open_until_us", TimeOrNull(status.openUntilUs)},
        {"locked_until_us", TimeOrNull(status.lockedUntilUs)},
        {"recovery_codes_left", static_cast<int64_t>(status.recoveryCodesLeft)},
    });
}

void PostConsoleStart(EndpointAuthHelper& helper, const crow::request&, crow::response& resp) {
    const auto person = RequirePlatformAdministrator(helper, resp);
    if (!person) return;
    const auto setup = CodesOf(helper).Start(
        person->personId, person->email, helper.GetTenantContext().displayName);
    resp = setup ? ConsoleJson({{"key", setup->key}, {"address", setup->address}})
                 : AlreadySetUp();
}

void PostConsoleConfirm(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    AnswerCode(helper, req, resp, /*confirming=*/true);
}

void PostConsoleCheck(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    AnswerCode(helper, req, resp, /*confirming=*/false);
}

void PostConsoleRecoveryCodes(
    EndpointAuthHelper& helper, const crow::request&, crow::response& resp) {
    const auto person = RequireConsoleOperator(helper, resp);
    if (!person) return;
    const auto codes = CodesOf(helper).NewRecoveryCodes(person->personId);
    resp = codes ? ConsoleJson({{"recovery_codes", ListOf(*codes)}})
                 : ConsoleProblem(
                       409, "Set up an authenticator first.", "console_code_not_set_up");
}

}  // namespace Endpoints
