#include "endpoints/console_operator.h"

#include <string_view>

#include "business_logic/auth/cookie_manager.h"
#include "business_logic/console/operator_code_check.h"
#include "business_logic/tenancy/control_database.h"
#include "business_logic/tenancy/platform_site.h"
#include "db_schema/people.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/table_helpers/people.h"
#include "util/error_codes.h"
#include "util/error_response.h"
#include "util/logging.h"

namespace Endpoints {
namespace {

crow::response Refused(int status, std::string_view detail, const char* code) {
    return ErrorResponse::Create(
        status == 503 ? ErrorCodes::kServiceUnavailable : ErrorCodes::kNotAuthorized,
        "Not available", status, detail, {{"code", code}});
}

std::string SessionToken(EndpointAuthHelper& helper) {
    const Auth::CookieManagerPtr cookies = helper.GetCookieManager();
    if (!cookies) return "";
    const auto found = cookies->GetCookies().find("session_token");
    return found == cookies->GetCookies().end() ? "" : found->second;
}

}  // namespace

bool RequirePlatformSite(EndpointAuthHelper& helper, crow::response& resp) {
    // Not Tenancy::IsPlatformSite, for which an unset key makes every site the
    // platform's: here that would open the console to each client's administrators.
    const std::string platformKey = Tenancy::ReadPlatformSiteKey();
    if (helper.App().GetTenancyMode() == Tenancy::TenancyMode::Control &&
        !platformKey.empty() && helper.GetTenantContext().siteKey == platformKey) {
        return true;
    }
    resp = Refused(403, "This is only on the platform's own site.", "not_platform_site");
    return false;
}

std::optional<ConsoleOperator> RequirePlatformAdministrator(
    EndpointAuthHelper& helper, crow::response& resp) {
    if (!helper.GetSession().IsLoggedIn()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return std::nullopt;
    }
    if (!RequirePlatformSite(helper, resp)) return std::nullopt;

    ConsoleOperator person;
    person.personId = helper.GetSession().GetPersonId();
    person.sessionToken = SessionToken(helper);
    bool allowed = false;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        allowed = !person.sessionToken.empty() && helper.GetSession().IsAdmin(transaction) &&
            !helper.IsSupportSession(transaction);
        if (!allowed) return;
        const KeyValueTable row = TableHelpers::People(helper.GetDatabaseHelper())
            .GetPersonById(transaction, person.personId);
        person.email = row.at(std::string(DbSchema::kPeopleEmail));
        person.name = StringTrim(row.at(std::string(DbSchema::kPeopleFirstName)) + " " +
            row.at(std::string(DbSchema::kPeopleLastName)));
    });
    if (!allowed) {
        resp = ErrorResponse::NotAuthorized("Admin required");
        return std::nullopt;
    }
    const auto control = helper.GetService<Tenancy::ControlAccess>();
    if (!control || !control->transactionProvider || !control->secretsAtRest) {
        LogError() << "[console] event=no_control_access (the app registers a "
                      "Tenancy::ControlAccess at start-up)\n";
        resp = Refused(503, "The console isn't available on this server.", "console_unavailable");
        return std::nullopt;
    }
    return person;
}

std::optional<ConsoleOperator> RequireConsoleOperator(
    EndpointAuthHelper& helper, crow::response& resp) {
    std::optional<ConsoleOperator> person = RequirePlatformAdministrator(helper, resp);
    if (!person) return std::nullopt;
    const Console::OperatorCodeCheck codes(*helper.GetService<Tenancy::ControlAccess>());
    if (!codes.IsOpen(person->personId, person->sessionToken)) {
        resp = Refused(403, "Type the code from your authenticator app to open the console.",
            "console_code_needed");
        return std::nullopt;
    }
    return person;
}

}  // namespace Endpoints
