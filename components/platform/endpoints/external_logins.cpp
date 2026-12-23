#include "external_logins.h"

#include "business_logic/auth/external_login_linker.h"
#include "business_logic/auth/proxy_trust.h"
#include "business_logic/auth/session.h"
#include "db_schema/auth_events.h"
#include "db_schema/person_external_logins.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/auth_events.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "util/error_response.h"

namespace Endpoints {
namespace {

template <typename Handler>
void RunHandler(WebApp* webApp, const crow::request& req, crow::response& resp, Handler handler) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();
        handler(endpointAuthHelper);
    }
    catch (const std::exception&) {
        resp = ErrorResponse::NotAuthenticated();
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/external_logins")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        GetExternalLogins(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/external_logins/remove")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        // Signed in first: a signed-out caller gets a 401 from
                        // RemoveExternalLogin whatever the body, so it isn't read.
                        Json::Value message;
                        if (helper.GetSession().IsLoggedIn() && !req.body.empty()) {
                            // Caught here, as RunHandler would answer 401.
                            try {
                                message = Json::Value::FromText(req.body);
                            }
                            catch (const std::exception&) {
                                resp = ErrorResponse::BadRequest("The body is not valid JSON.");
                                return;
                            }
                        }
                        RemoveExternalLogin(helper, req, resp, message);
                    });
                });
    }
} g_setupRouting;

}  // namespace

void GetExternalLogins(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request&,
    crow::response& resp) {
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Auth::Session& session = endpointAuthHelper.GetSession();
        if (!session.IsLoggedIn() || session.GetPersonId() <= 0) {
            resp = ErrorResponse::NotAuthenticated();
            return;
        }
        const int64_t personId = session.GetPersonId();
        TableHelpers::PersonExternalLogins logins(endpointAuthHelper.GetDatabaseHelper());
        Auth::ExternalLoginLinker linker(endpointAuthHelper.GetDatabaseHelper());

        Json::JsonArray links;
        for (const KeyValueTable& row : logins.ListForPerson(transaction, personId)) {
            auto column = [&](std::string_view name) { return row.at(std::string(name)); };
            links.emplace_back(Json::Value(Json::JsonObject{
                {"id", Json::Value(std::stoll(column(DbSchema::kPersonExternalLoginsId)))},
                {"provider", Json::Value(column(DbSchema::kPersonExternalLoginsProvider))},
                {"email", Json::Value(column(DbSchema::kPersonExternalLoginsEmail))},
                {"linked_us", Json::Value(std::stoll(column(DbSchema::kPersonExternalLoginsLinkedUs)))},
                {"last_used_us", Json::Value(std::stoll(column(DbSchema::kPersonExternalLoginsLastUsedUs)))} }));
        }
        Json::Value body(Json::JsonObject{
            {"has_password", Json::Value(linker.HasPassword(transaction, personId))},
            {"links", Json::Value(links)} });
        resp.code = 200;
        resp.set_header("Content-Type", "application/json");
        resp.write(body.ToString());
    });
}

void RemoveExternalLogin(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message) {
    if (!endpointAuthHelper.GetSession().IsLoggedIn()) {
        resp = ErrorResponse::NotAuthenticated();
        return;
    }
    const Json::Value* idValue = nullptr;
    if (!message.HasChild("id", &idValue) || !idValue->Is<int64_t>()) {
        resp = ErrorResponse::ValidationError("id is required");
        return;
    }
    const int64_t linkId = idValue->Get<int64_t>();
    const std::string clientIp = Auth::ResolveClientIp(req);
    const std::string userAgent = req.get_header_value("User-Agent");

    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Auth::Session& session = endpointAuthHelper.GetSession();
        if (!session.IsLoggedIn() || session.GetPersonId() <= 0) {
            resp = ErrorResponse::NotAuthenticated();
            return;
        }
        const int64_t personId = session.GetPersonId();
        TableHelpers::PersonExternalLogins logins(endpointAuthHelper.GetDatabaseHelper());
        std::string provider;
        for (const KeyValueTable& row : logins.ListForPerson(transaction, personId)) {
            if (row.at(std::string(DbSchema::kPersonExternalLoginsId)) == std::to_string(linkId)) {
                provider = row.at(std::string(DbSchema::kPersonExternalLoginsProvider));
            }
        }

        Auth::ExternalLoginLinker linker(endpointAuthHelper.GetDatabaseHelper());
        switch (linker.RemoveLink(transaction, personId, linkId)) {
        case Auth::RemoveLinkOutcome::Removed: {
            TableHelpers::AuthEvents authEvents(endpointAuthHelper.GetDatabaseHelper());
            authEvents.RecordEvent(
                transaction, DbSchema::kAuthEventsKindExternalLoginRemoved, personId,
                clientIp, userAgent,
                Json::Value(Json::JsonObject{ {"provider", Json::Value(provider)} }).ToString());
            resp = crow::response(200);
            return;
        }
        case Auth::RemoveLinkOutcome::LastWayIn:
            resp = ErrorResponse::BadRequest(
                "That is your only way to sign in. Set a password first "
                "(use Forgot password), or link another account.");
            return;
        case Auth::RemoveLinkOutcome::NotFound:
        default:
            resp = ErrorResponse::NotFound();
            return;
        }
    });
}

}  // namespace Endpoints
