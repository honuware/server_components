#include "reset_password.h"

#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/password_reset_helper.h"
#include "business_logic/auth/proxy_trust.h"
#include "db_schema/auth_events.h"
#include "db_schema/login_attempts.h"
#include "endpoints/password_rules.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/auth_events.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "util/error_response.h"
#include "util/thread_pool.h"

namespace Endpoints {

namespace {

constexpr std::string_view kInvalidLink = "reset link is invalid or expired";

// False, with a 400 in resp, when the body isn't JSON. Caught on its own, as
// HandlePost answers 500 for everything else.
bool ParseBody(const crow::request& req, crow::response& resp, Json::Value& message) {
    try {
        message = Json::Value::FromText(req.body);
        return true;
    }
    catch (const std::exception&) {
        resp = ErrorResponse::BadRequest("The body is not valid JSON.");
        return false;
    }
}

void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();
        if (req.body.empty()) {
            resp = ErrorResponse::BadRequest("Request body required");
        } else if (Json::Value message; ParseBody(req, resp, message)) {
            ResetPassword(endpointAuthHelper, req, resp, message);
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
        CROW_ROUTE(webApp->GetApp(), "/api/reset_password")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

void ResetPassword(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message) {
    const Json::Value* emailValue = nullptr;
    const Json::Value* secretValue = nullptr;
    const Json::Value* newPasswordValue = nullptr;
    if (!message.HasChild("email", &emailValue) ||
        !emailValue->Is<std::string>() ||
        emailValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("email is required");
        return;
    }
    if (!message.HasChild("secret", &secretValue) ||
        !secretValue->Is<std::string>() ||
        secretValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("secret is required");
        return;
    }
    if (!message.HasChild("new_password", &newPasswordValue) ||
        !newPasswordValue->Is<std::string>() ||
        newPasswordValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("new_password is required");
        return;
    }
    const std::string email = emailValue->Get<std::string>();
    const std::string secret = secretValue->Get<std::string>();
    const std::string newPassword = newPasswordValue->Get<std::string>();
    const std::string clientIp = Auth::ResolveClientIp(req);
    const std::string userAgent = req.get_header_value("User-Agent");

    // False, with the 429 in resp, once this address has had too many failures.
    const auto isLetThrough = [&](Transaction& transaction) {
        Auth::LoginGate gate(endpointAuthHelper.GetDatabaseHelper());
        if (gate.CheckBeforeResetPassword(
                transaction, endpointAuthHelper.GetSecretsHelper(),
                clientIp) == Auth::LoginGateResult::Allow) {
            return true;
        }
        resp = ErrorResponse::TooManyAttempts();
        return false;
    };

    // The password's rules come before the link, and outside a transaction, as the
    // leaked-password check waits on the network. Only the address that was typed
    // is known here: CompleteReset checks the name once the link is proven.
    bool letThrough = false;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) { letThrough = isLetThrough(transaction); });
    if (!letThrough) {
        return;
    }
    if (const auto problem = MakePasswordPolicy(endpointAuthHelper).Check(
            newPassword, Auth::PersonInfo{ email, "", "" })) {
        resp = PasswordRefused(*problem, "new_password");
        return;
    }

    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            // Again: others from this address may have failed meanwhile.
            if (!isLetThrough(transaction)) {
                return;
            }

            Auth::PasswordResetHelper helper(endpointAuthHelper.GetDatabaseHelper());
            const Auth::PasswordResetResult result = helper.CompleteReset(
                transaction,
                endpointAuthHelper.GetSecretsHelper(),
                email, secret, newPassword);
            if (result.passwordProblem) {
                // Not a failure to count: the link was right, and still works.
                resp = PasswordRefused(*result.passwordProblem, "new_password");
                return;
            }
            const bool success =
                result.outcome == Auth::PasswordResetOutcome::Success;
            if (success) {
                TableHelpers::AuthEvents authEvents(
                    endpointAuthHelper.GetDatabaseHelper());
                authEvents.RecordEvent(transaction,
                    DbSchema::kAuthEventsKindPasswordResetCompleted,
                    result.personId, clientIp, userAgent, /*detailJson=*/"");
                resp = crow::response(200);
            } else {
                resp = ErrorResponse::ValidationError(kInvalidLink);
            }

            // Recorded write-behind, LAST: no synchronous SQL may follow a
            // queued task that uses the database. Only failures count
            // toward the per-IP cap.
            auto provider = endpointAuthHelper.GetTransactionProvider();
            auto db = endpointAuthHelper.GetDatabaseHelper();
            ThreadPool::GetInstance().Queue([provider, db, email, clientIp, success]() {
                try {
                    provider->RunInTransaction([&](Transaction& tx) {
                        TableHelpers::LoginAttempts attempts(db);
                        attempts.RecordAttempt(
                            tx, email, clientIp,
                            DbSchema::kLoginAttemptsKindPasswordReset,
                            success);
                    });
                } catch (...) {
                    // Fire-and-forget — never crash the worker.
                }
            });
        });
}

}  // namespace Endpoints
