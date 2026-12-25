#include "password_rules.h"

#include <exception>
#include <memory>
#include <utility>

#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/http/http_client.h"

namespace Endpoints {

namespace {

void HandleGet(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        const Json::Value rules = GetPasswordRules(*webApp, endpointAuthHelper, req, resp);
        if (resp.code == 200) {
            // Each studio's answer is its own (control mode picks the site from
            // this header).
            resp.set_header("Cache-Control", "no-cache");
            resp.set_header("Vary", "X-Honuware-Site");
            resp.set_header("Content-Type", "application/json");
            resp.write(rules.ToString());
        }
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/password_rules")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp);
                });
    }
} g_setupRouting;

Auth::PasswordRules LoadRules(EndpointAuthHelper& endpointAuthHelper) {
    Auth::PasswordRules rules;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        rules = Auth::LoadPasswordRules(transaction, endpointAuthHelper.GetSecretsHelper());
    });
    return rules;
}

}  // namespace

Json::Value GetPasswordRules(
    WebApp&,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request&,
    crow::response& resp) {
    const Auth::PasswordRules rules = LoadRules(endpointAuthHelper);
    resp.code = 200;
    return Json::Value(Json::JsonObject{
        { "min_length", Json::Value(rules.minLength) },
        { "max_length", Json::Value(Auth::PasswordRules::kMaxLength) },
        { "require_mix", Json::Value(rules.requireMix) },
        { "check_leaked", Json::Value(rules.checkLeaked) } });
}

Auth::PasswordPolicy MakePasswordPolicy(EndpointAuthHelper& endpointAuthHelper) {
    Auth::LeakedPasswordCheckerPtr checker =
        endpointAuthHelper.GetService<Auth::LeakedPasswordChecker>();
    if (!checker) {
        checker = std::make_shared<Auth::PwnedPasswordsChecker>(Http::MakeHttpClient());
    }
    return Auth::PasswordPolicy(LoadRules(endpointAuthHelper), std::move(checker));
}

crow::response PasswordRefused(
    const Auth::PasswordProblem& problem, std::string_view field) {
    return ErrorResponse::ValidationError(problem.sentence, field, problem.code);
}

}  // namespace Endpoints
