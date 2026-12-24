#include "set_user_info.h"

#include "endpoints/endpoint_auth_helper.h"
#include "business_logic/auth/email_change_helper.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/proxy_trust.h"
#include "business_logic/auth/session.h"
#include "db_schema/auth_events.h"
#include "sql_util/table_helpers/auth_events.h"
#include "sql_util/table_helpers/people.h"
#include "util/error_response.h"
#include "util/json_value.h"

namespace Endpoints {
namespace {

void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();

        if (req.body.empty()) {
            // Missing fields are not an error, but missing body isn't useful either.
            // Keep behavior consistent with other endpoints.
            resp = ErrorResponse::BadRequest("No message body.");
            resp.end();
            return;
        }

        SetUserInfo(endpointAuthHelper, req, resp, Json::Value::FromText(req.body));
    }
    catch (...) {
        resp = ErrorResponse::NotAuthenticated();
    }

    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/set_user_info")
            .methods(crow::HTTPMethod::POST)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

} // namespace

void SetUserInfo(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message) {
    auto tp = endpointAuthHelper.GetTransactionProvider();
    if (!tp) {
        resp = ErrorResponse::NotAuthenticated();
        return;
    }

    // We require a JSON object, but fields are optional.
    if (!message.HasChildren()) {
        resp = ErrorResponse::BadRequest("Invalid JSON object.");
        return;
    }

    try {
        const std::string clientIp = Auth::ResolveClientIp(req);
        const std::string userAgent = req.get_header_value("User-Agent");
        int personId = 0;
        Auth::PersonInfo info;
        std::string email;
        bool emailChangePending = false;
        bool wrongPassword = false;
        bool justLocked = false;
        bool accepted = false;

        const auto& obj = message.GetChildren();

        // Missing fields are NOT an error.
        auto readString = [&](const char* field, std::string& out) {
            auto it = obj.find(field);
            if (it != obj.end() && it->second.Is<std::string>()) {
                out = it->second.Get<std::string>();
                return true;
            }
            return false;
        };

        // The email first, in a transaction of its own: it holds the count of
        // wrong passwords and of confirmation mails, and a name or header the
        // database refuses below must not undo either.
        tp->RunInTransaction([&](Transaction& transaction) {
            Auth::Session& session = endpointAuthHelper.GetSession();
            if (!session.IsLoggedIn()) {
                resp = ErrorResponse::NotAuthenticated();
                return;
            }

            personId = session.GetPersonId();
            if (personId <= 0) {
                resp = ErrorResponse::NotAuthenticated();
                return;
            }

            Auth::PersonHelper personHelper(endpointAuthHelper.GetDatabaseHelper());

            // Start with current data so UpdateInfo can update the subset we change.
            if (!personHelper.LookupPerson(transaction, personId, info)) {
                resp = ErrorResponse::NotAuthenticated();
                return;
            }

            email = info.email;

            // Security finding S3: a new address is never written here. With
            // the current password, a confirmation link goes to it, and the
            // account keeps its old address until the link is followed. The
            // account's own address (as the account page always sends it) is
            // no change and needs no password. A refused change changes
            // nothing, the names included.
            std::string newEmail;
            // An empty email, like a missing one, is not a change.
            if (readString("email", newEmail) && !newEmail.empty()) {
                std::string currentPassword;
                readString("current_password", currentPassword);
                Auth::EmailChangeHelper emailChangeHelper(
                    endpointAuthHelper.GetDatabaseHelper());
                switch (emailChangeHelper.RequestChange(
                        transaction,
                        endpointAuthHelper.GetSecretsHelper(),
                        endpointAuthHelper.GetMailHelper(),
                        personId, currentPassword, newEmail, clientIp)) {
                case Auth::EmailChangeRequestOutcome::Unchanged:
                    break;
                case Auth::EmailChangeRequestOutcome::Mailed:
                    emailChangePending = true;
                    break;
                case Auth::EmailChangeRequestOutcome::WrongPasswordLockedAccount:
                    justLocked = true;
                    [[fallthrough]];
                case Auth::EmailChangeRequestOutcome::WrongPassword:
                    wrongPassword = !currentPassword.empty();
                    resp = ErrorResponse::InvalidCredentials(
                        "The current password you entered is incorrect");
                    return;
                case Auth::EmailChangeRequestOutcome::NoPassword:
                    resp = ErrorResponse::ValidationError(
                        "This account has no password. Set one with Forgot password, "
                        "then change the email address.");
                    return;
                case Auth::EmailChangeRequestOutcome::InvalidAddress:
                    resp = ErrorResponse::ValidationError(
                        TableHelpers::IsReservedEmailAddress(newEmail)
                            ? std::string(Auth::kUnreachableEmailMessage)
                            : "That email address can't be used.");
                    return;
                case Auth::EmailChangeRequestOutcome::AddressTaken:
                    resp = ErrorResponse::ValidationError(
                        "Another account already uses that email address.");
                    return;
                case Auth::EmailChangeRequestOutcome::TooManyPasswordAttempts:
                    resp = ErrorResponse::TooManyAttempts();
                    return;
                case Auth::EmailChangeRequestOutcome::TooManyMails:
                    resp = ErrorResponse::TooManyAttempts(
                        "Too many confirmation emails have been "
                        "sent. Please try again later.");
                    return;
                }
            }
            accepted = true;
        });

        if (wrongPassword) {
            // The forensic log, as at sign-in.
            tp->RunInTransaction([&](Transaction& transaction) {
                TableHelpers::AuthEvents authEvents(
                    endpointAuthHelper.GetDatabaseHelper());
                authEvents.RecordEvent(transaction,
                    DbSchema::kAuthEventsKindLoginFailure,
                    personId, clientIp, userAgent, /*detailJson=*/"");
                if (justLocked) {
                    authEvents.RecordEvent(transaction,
                        DbSchema::kAuthEventsKindAccountLocked,
                        personId, clientIp, userAgent, /*detailJson=*/"");
                }
            });
        }
        if (!accepted) {
            return;
        }

        tp->RunInTransaction([&](Transaction& transaction) {
            Auth::PersonHelper personHelper(endpointAuthHelper.GetDatabaseHelper());

            // UpdateInfo changes the names only.
            info.email.clear();
            readString("first_name", info.firstName);
            readString("last_name", info.lastName);
            personHelper.UpdateInfo(transaction, email, info);

            if (emailChangePending) {
                TableHelpers::AuthEvents authEvents(
                    endpointAuthHelper.GetDatabaseHelper());
                authEvents.RecordEvent(transaction,
                    DbSchema::kAuthEventsKindEmailChangeRequested,
                    personId, clientIp, userAgent, /*detailJson=*/"");
            }

            // email_change: "pending" when a confirmation link went to the
            // new address, "none" otherwise.
            resp = crow::response(200);
            resp.set_header("Content-Type", "application/json");
            resp.write(Json::Value(Json::JsonObject{
                { "email_change", Json::Value(std::string(
                    emailChangePending ? "pending" : "none")) },
            }).ToString());
        });
    }
    catch (...) {
        resp = ErrorResponse::NotAuthenticated();
    }
}

} // namespace Endpoints