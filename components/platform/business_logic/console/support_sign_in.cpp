#include "support_sign_in.h"

#include <algorithm>

#include "business_logic/assistant/engine/assistant_text.h"
#include "business_logic/auth/auth_helper.h"
#include "business_logic/tenancy/tenant_context.h"
#include "db_schema/auth_events.h"
#include "db_schema/roles.h"
#include "sql_util/table_helpers/auth_events.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/sessions.h"
#include "sql_util/table_helpers/support_access.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "util/aws/aws_signature.h"
#include "util/json_value.h"

namespace Console {
namespace {

constexpr size_t kTokenBytes = 32;

int64_t Microseconds(std::chrono::microseconds time) { return time.count(); }

std::string DetailJson(const SupportVisit& visit) {
    return Json::Value(Json::JsonObject{
        {"operator", Json::Value(visit.operatorName)},
        {"reason", Json::Value(visit.reason)},
        {"until_us", Json::Value(visit.untilUs)},
    }).ToString();
}

}  // namespace

std::chrono::minutes ReadSupportTime(const Util::EnvironmentReader& environment) {
    const std::string value = environment(kSupportMinutesEnvVar).value_or("");
    const bool isShortNumber = !value.empty() && value.size() <= 3 &&
        std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!isShortNumber || std::stoi(value) < 1 || std::stoi(value) > 480) {
        return kDefaultSupportTime;
    }
    return std::chrono::minutes(std::stoi(value));
}

SupportLink CreateSupportLink(const Tenancy::ControlAccess& control,
    std::string_view platformSiteKey, std::string_view siteKey, std::string_view reason,
    const SupportOperator& supportOperator, const std::optional<std::string>& developmentPort) {
    SupportLink link;
    const std::string trimmed(StringTrim(reason));
    const size_t length = Assistant::CharacterCount(trimmed);
    if (length < kShortestSupportReason || length > kLongestSupportReason) {
        link.problem = SupportLink::Problem::BadReason;
        return link;
    }
    if (siteKey == platformSiteKey) {
        link.problem = SupportLink::Problem::PlatformSite;
        return link;
    }
    Auth::AuthHelper random;
    const std::string token = random.Base64Encode(random.RandomBytes(kTokenBytes));
    control.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        const auto site =
            TableHelpers::Tenants(control.databaseHelper).LookupBySiteKey(transaction, siteKey);
        if (!site || site->status != DbSchema::kTenantStatusActive) {
            link.problem = SupportLink::Problem::UnknownSite;
            return;
        }
        const auto domain = TableHelpers::TenantDomains(control.databaseHelper)
            .ActivePrimary(transaction, site->id);
        if (!domain) {
            link.problem = SupportLink::Problem::NoAddress;
            return;
        }
        TableHelpers::SupportSignInRow row;
        row.tenantId = site->id;
        row.operatorPersonId = supportOperator.personId;
        row.operatorName = supportOperator.name;
        row.reason = trimmed;
        link.expiresUs = TableHelpers::SupportAccess().AddSignIn(
            transaction, Aws::Sha256Hex(token), row, Microseconds(kSupportTokenTime));
        link.url = (developmentPort ? "http://" : "https://") + domain->domain +
            (developmentPort && !developmentPort->empty() ? ":" + *developmentPort : "") +
            std::string(kSupportPagePath) + "#" + token;
    });
    return link;
}

SupportVisit UseSupportToken(const Tenancy::ControlAccess& control, int64_t tenantId,
    std::string_view token, std::chrono::minutes lasts) {
    SupportVisit visit;
    control.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        visit = SupportVisit{};
        TableHelpers::SupportAccess access;
        const auto signIn = access.LookupForUpdate(transaction, Aws::Sha256Hex(token));
        if (!signIn) return;
        if (signIn->usedUs) {
            // Only its own site is told more than that it isn't one.
            if (signIn->tenantId == tenantId) visit.problem = SupportVisit::Problem::Used;
            return;
        }
        const int64_t nowUs =
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        if (signIn->tenantId != tenantId || signIn->expiresUs <= nowUs) {
            access.MarkUsed(transaction, signIn->id, "");
            if (signIn->tenantId == tenantId) visit.problem = SupportVisit::Problem::Expired;
            return;
        }
        visit.problem = SupportVisit::Problem::None;
        visit.sessionToken =
            transaction.RunSqlStatementReturningOneValue("SELECT gen_random_uuid()");
        visit.lifetimeUs = Microseconds(lasts);
        visit.untilUs = nowUs + visit.lifetimeUs;
        visit.operatorName = signIn->operatorName;
        visit.reason = signIn->reason;
        access.MarkUsed(transaction, signIn->id, Aws::Sha256Hex(visit.sessionToken));
        access.AddStarted(transaction, *signIn, visit.untilUs);
    });
    return visit;
}

void OpenSupportSession(Transaction& transaction, DatabaseHelper databaseHelper,
    const SupportVisit& visit, std::string_view ip, std::string_view userAgent) {
    const int64_t personId = TableHelpers::People(databaseHelper).EnsureSupportPerson(transaction);
    if (transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT id FROM roles WHERE name = $1", DbSchema::kRoleNameAdmin).empty()) {
        throw std::runtime_error("The site has no administrator role");
    }
    transaction.RunSqlStatement(
        "INSERT INTO role_assignments (person_id, role_id) "
        "SELECT $1::bigint, r.id FROM roles r WHERE r.name = $2 AND NOT EXISTS ("
        "SELECT 1 FROM role_assignments a WHERE a.person_id = $1::bigint AND a.role_id = r.id)",
        StringFromInt(personId), DbSchema::kRoleNameAdmin);
    TableHelpers::Sessions(databaseHelper).AddSessionWithToken(
        transaction, personId, visit.sessionToken, visit.lifetimeUs);
    TableHelpers::AuthEvents(databaseHelper).RecordEvent(transaction,
        DbSchema::kAuthEventsKindSupportSessionStarted, personId, ip, userAgent,
        DetailJson(visit));
}

void RecordSupportEnded(const Tenancy::ControlAccess& control, int64_t tenantId,
    std::string_view sessionToken) {
    control.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        TableHelpers::SupportAccess access;
        if (const auto signIn =
                access.LookupBySession(transaction, tenantId, Aws::Sha256Hex(sessionToken))) {
            access.AddEnded(transaction, *signIn);
        }
    });
}

}  // namespace Console
