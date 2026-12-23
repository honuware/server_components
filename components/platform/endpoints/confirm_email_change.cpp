#include "confirm_email_change.h"

#include "business_logic/auth/email_change_helper.h"
#include "business_logic/auth/proxy_trust.h"
#include "db_schema/auth_events.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/auth_events.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

constexpr std::string_view kInvalidLink = "email change link is invalid or expired";

void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();
        if (req.body.empty()) {
            resp = ErrorResponse::BadRequest("Request body required");
        } else {
            ConfirmEmailChange(endpointAuthHelper, req, resp, Json::Value::FromText(req.body));
        }
    }
    catch (std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/confirm_email_change")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

bool ReadRequiredString(
    const Json::Value& message, const char* field, std::string& out) {
    const Json::Value* value = nullptr;
    if (!message.HasChild(field, &value) || !value->Is<std::string>() ||
        value->Get<std::string>().empty()) {
        return false;
    }
    out = value->Get<std::string>();
    return true;
}

}  // namespace

void ConfirmEmailChange(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message) {
    std::string email;
    std::string newEmail;
    std::string secret;
    if (!ReadRequiredString(message, "email", email)) {
        resp = ErrorResponse::ValidationError("email is required");
        return;
    }
    if (!ReadRequiredString(message, "new_email", newEmail)) {
        resp = ErrorResponse::ValidationError("new_email is required");
        return;
    }
    if (!ReadRequiredString(message, "secret", secret)) {
        resp = ErrorResponse::ValidationError("secret is required");
        return;
    }

    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            Auth::EmailChangeHelper helper(endpointAuthHelper.GetDatabaseHelper());
            const Auth::EmailChangeConfirmResult result = helper.ConfirmChange(
                transaction,
                endpointAuthHelper.GetSecretsHelper(),
                endpointAuthHelper.GetMailHelper(),
                email, newEmail, secret);
            switch (result.outcome) {
            case Auth::EmailChangeConfirmOutcome::Changed: {
                TableHelpers::AuthEvents authEvents(
                    endpointAuthHelper.GetDatabaseHelper());
                authEvents.RecordEvent(transaction,
                    DbSchema::kAuthEventsKindEmailChanged,
                    result.personId, Auth::ResolveClientIp(req),
                    req.get_header_value("User-Agent"),
                    Json::Value(Json::JsonObject{
                        { "from", Json::Value(result.oldEmail) },
                        { "to", Json::Value(result.newEmail) },
                    }).ToString());
                resp = crow::response(200);
                resp.set_header("Content-Type", "application/json");
                resp.write(Json::Value(Json::JsonObject{
                    { "email", Json::Value(result.newEmail) },
                }).ToString());
                break;
            }
            case Auth::EmailChangeConfirmOutcome::AddressTaken:
                resp = ErrorResponse::ValidationError(
                    "Another account already uses that email address.");
                break;
            case Auth::EmailChangeConfirmOutcome::InvalidLink:
                resp = ErrorResponse::ValidationError(kInvalidLink);
                break;
            }
        });
}

}  // namespace Endpoints
