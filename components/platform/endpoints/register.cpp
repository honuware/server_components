#include "register.h"

#include <cstdint>
#include <optional>

#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/password_rules.h"
#include "endpoints/registration_hooks.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/proxy_trust.h"
#include "db_schema/login_attempts.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "sql_util/table_helpers/people.h"
#include "util/error_response.h"
#include "util/json_value.h"

namespace Endpoints {

namespace {

// Phase 3.1 of the security review: register used to be
// `/api/register/<firstName>/<lastName>/<email>/<password>` — passwords in
// URL paths leak into access logs (CloudFront, any reverse proxy),
// browser history, the `Referer` header on outbound links, and Crow's
// own request URL field. The endpoint is now POST with a JSON body and
// the password never appears in a URL.
void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();
        if (req.body.empty()) {
            resp = ErrorResponse::BadRequest("Request body required");
        } else {
            Register(endpointAuthHelper, req, resp, Json::Value::FromText(req.body));
        }
    }
    catch (std::exception& e) {
        resp = ErrorResponse::ValidationError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/register")
            .methods(crow::HTTPMethod::POST)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

// Counts this request when it is within the limits, and returns the id it was
// counted under; nothing when it is over them. In a transaction of its own,
// committed before the account is made: a request that goes on to fail must count
// too, or somebody could go on sending those.
std::optional<std::int64_t> CountTowardsTheLimit(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    const Json::Value& message) {
    const Json::Value* emailValue = nullptr;
    // As the account's address is stored, so spaces around it don't make it a
    // different one here. Empty when there is none: only the IP counts then.
    const std::string email =
        message.HasChild("email", &emailValue) && emailValue->Is<std::string>()
            ? TableHelpers::NormalizePersonEmail(emailValue->Get<std::string>())
            : std::string();
    const std::string clientIp = Auth::ResolveClientIp(req);

    std::optional<std::int64_t> attemptId;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            Auth::LoginGate gate(endpointAuthHelper.GetDatabaseHelper());
            if (gate.CheckBeforeRegister(
                    transaction, endpointAuthHelper.GetSecretsHelper(),
                    email, clientIp) == Auth::LoginGateResult::Allow) {
                TableHelpers::LoginAttempts attempts(endpointAuthHelper.GetDatabaseHelper());
                attemptId = attempts.RecordAttempt(
                    transaction, email, clientIp,
                    DbSchema::kLoginAttemptsKindRegister, /*success=*/true);
            }
        });
    return attemptId;
}

// For a request that did nothing but be told which password rule it doesn't meet.
void UncountTowardsTheLimit(EndpointAuthHelper& endpointAuthHelper, std::int64_t attemptId) {
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            TableHelpers::LoginAttempts(endpointAuthHelper.GetDatabaseHelper())
                .RemoveAttempt(transaction, attemptId);
        });
}

}  // namespace

void Register(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message) {
    const std::optional<std::int64_t> attemptId =
        CountTowardsTheLimit(endpointAuthHelper, req, message);
    if (!attemptId) {
        resp = ErrorResponse::TooManyAttempts();
        return;
    }
    if (!message.HasChildren()) {
        resp = ErrorResponse::ValidationError("Request body required");
        return;
    }

    // Validate every field up front so a missing one returns a clean
    // 422 before we touch the database. We don't echo the field name
    // beyond what's structurally needed; the message just says "field
    // required".
    const Json::Value* firstNameValue = nullptr;
    const Json::Value* lastNameValue = nullptr;
    const Json::Value* emailValue = nullptr;
    const Json::Value* passwordValue = nullptr;
    if (!message.HasChild("first_name", &firstNameValue) ||
        !firstNameValue->Is<std::string>() ||
        firstNameValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("first_name is required");
        return;
    }
    if (!message.HasChild("last_name", &lastNameValue) ||
        !lastNameValue->Is<std::string>() ||
        lastNameValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("last_name is required");
        return;
    }
    if (!message.HasChild("email", &emailValue) ||
        !emailValue->Is<std::string>() ||
        emailValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("email is required");
        return;
    }
    if (!message.HasChild("password", &passwordValue) ||
        !passwordValue->Is<std::string>() ||
        passwordValue->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("password is required");
        return;
    }

    std::string firstName = firstNameValue->Get<std::string>();
    std::string lastName = lastNameValue->Get<std::string>();
    std::string email = emailValue->Get<std::string>();
    std::string password = passwordValue->Get<std::string>();

    // Before the address is looked up, so a refusal says nothing about whether it
    // has an account.
    const Auth::PersonInfo info{ email, firstName, lastName };
    if (const auto problem = MakePasswordPolicy(endpointAuthHelper).Check(password, info)) {
        // Choosing one the rules allow can take a few goes, and mustn't use up the
        // sign-ups of this address, or of everybody on this wifi.
        UncountTowardsTheLimit(endpointAuthHelper, *attemptId);
        resp = PasswordRefused(*problem, "password");
        return;
    }

    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            Auth::PersonHelper personHelper(
                endpointAuthHelper.GetDatabaseHelper());
            // An address that has an account gets the same answer as a new
            // one, or anybody could ask here who has an account. Its owner
            // gets an email that says so.
            const bool isNew = personHelper.RegisterPersonOrTellTheOwner(
                transaction,
                endpointAuthHelper.GetSecretsHelper(),
                endpointAuthHelper.GetMailHelper(),
                info,
                password);

            // Best-effort app-supplied post-registration hook (e.g. converting
            // pending gift-permission invitations). Registered by the app via
            // WebApp::SetService<Endpoints::PostRegisterHook>; absent for consumers
            // with no post-register step. This must NEVER block registration.
            if (auto hook = endpointAuthHelper.GetService<PostRegisterHook>();
                isNew && hook && hook->onRegistered) {
                try {
                    TableHelpers::People people(endpointAuthHelper.GetDatabaseHelper());
                    KeyValueTable personKv = people.LookupPersonByEmail(transaction, email);
                    if (!personKv.empty()) {
                        int64_t newPersonId = std::stoll(
                            personKv.at(std::string(DbSchema::kPeopleId)));
                        hook->onRegistered(
                            endpointAuthHelper, transaction, newPersonId, email);
                    }
                } catch (const std::exception&) {
                    // Swallow — post-register follow-up must not prevent registration
                }
            }

            resp = crow::response(200);
        });
}

}  // namespace Endpoints
