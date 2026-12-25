#include "endpoint_auth_helper.h"

#include <set>
#include <stdexcept>
#include <string>

#include "business_logic/auth/cookie_manager.h"
#include "business_logic/console/support_rules.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "endpoints/request_site.h"
#include "util/error_codes.h"
#include "util/error_response.h"
#include "util/json_value.h"
#include "sql_util/table_helpers/admin_table_permissions.h"
#include "sql_util/table_helpers/admin_top_level_tables.h"
#include "sql_util/table_helpers/admin_nested_tables.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/role_permissions.h"
#include "db_schema/people.h"
#include "db_schema/permissions.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "db_schema/role_assignments.h"
#include "db_schema/role_permissions.h"
#include "util/logging.h"

EndpointAuthHelper::EndpointAuthHelper(
    WebApp& app,
    const crow::request& req,
    crow::response& res)
    : app_(app),
      request_(req),
      response_(res) {
    // Bind the session to the global database for now; ResolveTenant() rebinds it
    // to the tenant database once Initialize() resolves the request's tenant.
    session_.emplace(app.GetDatabaseHelper());
}

void EndpointAuthHelper::ResolveTenant() {
    // Route this request to its tenant, if tenancy is wired. TenantResolutionGuard
    // has already refused an unknown/suspended/contradicting site upstream, but not
    // on every path (it lets anything under /api/health through), so a request
    // whose site isn't found is refused here too. It must never go on to the
    // deployment's global database, which is some other site's.
    const std::shared_ptr<Tenancy::TenantResourceRegistry> registry =
        app_.GetTenantResourceRegistry();
    const bool manySites = app_.GetTenancyMode() == Tenancy::TenancyMode::Control;
    if (app_.GetTenantResolver() && (registry || manySites)) {
        const Endpoints::RequestSite site = Endpoints::RequestSiteFor(app_, request_);
        if (!registry || site.outcome != Endpoints::RequestSite::Outcome::Found) {
            throw std::runtime_error("This request's site wasn't found");
        }
        tenantContext_ = site.tenant;
        tenantResources_ = registry->GetOrCreate(tenantContext_);
    }

    // (Re)bind the session to the effective database — the tenant's when resolved,
    // the global otherwise — so session role/permission reads run against it.
    session_.emplace(GetDatabaseHelper());
}

void EndpointAuthHelper::Initialize() {
    ResolveTenant();
    cookieManager_ = app_.GetCookieManagerFactory()->CreateCookieManager(
        app_, request_, response_);
    try {
        GetTransactionProvider()->RunInTransaction(
            [&](Transaction& transaction) {
                session_->InitializeFromFromCookie(transaction, cookieManager_);
                // Phase 4.2/4.3: build the tenant's mail (+ app Square) services
                // once, inside THIS transaction — it completes before any endpoint
                // transaction, so it never re-enters the tenant's pool-of-1.
                if (tenantResources_) {
                    tenantResources_->EnsureServices(transaction);
                }
            });
    }
    // Swallowed, so the request carries on as signed-out rather than failing --
    // but no longer silently. On 10/15/2026 a dead database connection failed
    // every request here and nothing reached the log, so signed-in people just
    // appeared signed out. One line a minute (with how many were held back)
    // says it is happening. It also surfaces a tenant whose mail settings
    // cannot be built (EnsureServices), which used to fail here quietly too.
    catch (const std::exception& e) {
        LogRequestSetupFailure(e.what());
    }
    catch (...) {
        LogRequestSetupFailure("unknown exception");
    }
}

void EndpointAuthHelper::InitializeTenantOnly() {
    ResolveTenant();
}

void EndpointAuthHelper::LogRequestSetupFailure(std::string_view what) {
    int64_t suppressed = 0;
    if (app_.GetRequestSetupLogThrottle().ShouldLog(&suppressed)) {
        LogError() << "[endpoint_auth] event=request_setup_failed"
                   << " path=" << request_.url
                   << " error=\"" << what << "\""
                   << " suppressed_since_last=" << suppressed << "\n";
    }
}

const Tenancy::TenantContext& EndpointAuthHelper::GetTenantContext() const {
    return tenantContext_;
}

Tenancy::TenantResourcesPtr EndpointAuthHelper::GetTenantResources() const {
    return tenantResources_;
}

WebApp& EndpointAuthHelper::App() {
    return app_;
}

const crow::request& EndpointAuthHelper::Request() const {
    return request_;
}

crow::response& EndpointAuthHelper::Response() {
    return response_;
}

Auth::Session& EndpointAuthHelper::GetSession() {
    return *session_;
}

DbSchema::DatabaseInfo EndpointAuthHelper::GetDatabaseInfo() const {
    return app_.GetDatabaseInfo();
}

Secrets::SecretsHelperPtr EndpointAuthHelper::GetSecretsHelper() const {
    // Phase 4.1: re-pointed to the resolved tenant's SecretsHelper; falls back to
    // the deployment's global SecretsHelper when no tenant secrets are wired.
    const Secrets::SecretsHelperPtr secrets =
        tenantResources_ && tenantResources_->secretsHelper
            ? tenantResources_->secretsHelper : app_.GetSecretsHelper();
    // Whatever route a support session comes to, it saves no payment key.
    return session_->IsLoggedIn()
        ? Console::GuardPaymentKeys(secrets, GetDatabaseHelper(), session_->GetPersonId())
        : secrets;
}

Mail::MailHelperPtr EndpointAuthHelper::GetMailHelper() const {
    // Phase 4.3: re-pointed to the resolved tenant's MailHelper (built by
    // EnsureServices during Initialize); falls back to the deployment's global
    // MailHelper when no tenant mail is wired.
    if (tenantResources_ && tenantResources_->mailHelper) {
        return tenantResources_->mailHelper;
    }
    return app_.GetMailHelper();
}

TransactionProviderPtr EndpointAuthHelper::GetTransactionProvider() const {
    // Re-pointed to the resolved tenant's provider (Phase 3.2); falls back to the
    // deployment's global provider when no tenant is resolved.
    if (tenantResources_ && tenantResources_->transactionProvider) {
        return tenantResources_->transactionProvider;
    }
    return app_.GetTransactionProvider();
}

DatabaseHelper EndpointAuthHelper::GetDatabaseHelper() const {
    // Re-pointed to the resolved tenant's database (Phase 3.2); falls back to the
    // deployment's global database when no tenant is resolved.
    if (tenantResources_ && tenantResources_->databaseHelper) {
        return *tenantResources_->databaseHelper;
    }
    return app_.GetDatabaseHelper();
}

Auth::CookieManagerPtr EndpointAuthHelper::GetCookieManager() const {
    return cookieManager_;
}

const std::string& EndpointAuthHelper::GetDatabaseName() const {
    return app_.GetDatabaseName();
}

StringArray EndpointAuthHelper::GetPermissionGrantedTables(
    Transaction& transaction) {
    StringArray tables;
    if (!session_->IsLoggedIn()) {
        return tables;
    }

    // Collect every permission id the user holds through their roles...
    int64_t personId = session_->GetPersonId();
    TableHelpers::RoleAssignments ra(GetDatabaseHelper());
    KeyValueTableArray assignments = ra.GetRoleAssignmentsForPerson(
        transaction, personId);

    TableHelpers::RolePermissions rp(GetDatabaseHelper());
    std::set<int64_t> userPermissionIds;
    for (const auto& kv : assignments) {
        int64_t roleId = std::stoll(
            kv.at(std::string(DbSchema::kRoleAssignmentsRoleId)));
        KeyValueTableArray rpRows = rp.GetRolePermissionsForRole(
            transaction, roleId);
        for (const auto& rpKv : rpRows) {
            int64_t permId = std::stoll(
                rpKv.at(std::string(DbSchema::kRolePermissionsPermissionId)));
            userPermissionIds.insert(permId);
        }
    }
    if (userPermissionIds.empty()) {
        return tables;
    }

    // ...then the tables each of those permissions unlocks.
    std::set<std::string> tableSet;
    TableHelpers::AdminTablePermissions atp(GetDatabaseHelper());
    for (int64_t permId : userPermissionIds) {
        for (const auto& t : atp.GetTablesForPermissionId(transaction, permId)) {
            if (tableSet.insert(t).second) {
                tables.push_back(t);
            }
        }
    }
    return tables;
}

StringArray EndpointAuthHelper::GetAllowedTables(Transaction& transaction) {
    StringArray tables = app_.GetAllowedTables(transaction);

    try {
        if (session_->IsLoggedIn()) {
            std::set<std::string> tableSet(tables.begin(), tables.end());

            auto addTablesIfNew = [&](const StringArray& newTables) {
                for (const auto& t : newTables) {
                    if (tableSet.find(t) == tableSet.end()) {
                        tables.push_back(t);
                        tableSet.insert(t);
                    }
                }
            };

            if (session_->IsAdmin(transaction)) {
                // Admins get all admin tables
                TableHelpers::AdminTopLevelTables adminTopLevel(GetDatabaseHelper());
                addTablesIfNew(adminTopLevel.GetAdminTopLevelTables(transaction));

                TableHelpers::AdminNestedTables adminNested(GetDatabaseHelper());
                addTablesIfNew(adminNested.GetAdminNestedTables(transaction));
            } else {
                // Non-admin users: tables granted through their permissions
                // (admin_table_permissions), on top of the app's base list.
                addTablesIfNew(GetPermissionGrantedTables(transaction));
            }
        }
    } catch (const std::exception& e) {
        LogWarning() << "GetAllowedTables admin check failed: " << e.what() << std::endl;
    } catch (...) {
        LogWarning() << "GetAllowedTables admin check failed with unknown exception" << std::endl;
    }

    return tables;
}

bool EndpointAuthHelper::IsTableAllowed(
    Transaction& transaction, std::string_view tableName) {
    StringArray tables = GetAllowedTables(transaction);
    std::set<std::string> tableSet(tables.begin(), tables.end());
    return tableSet.find(std::string(tableName)) != tableSet.end();
}

void EndpointAuthHelper::RequireTableAllowed(
    Transaction& transaction, std::string_view tableName) {
    if (IsTableAllowed(transaction, tableName)) {
        return;
    }
    if (!session_->IsLoggedIn()) {
        throw LoginRequiredError("Login required");
    }
    throw std::invalid_argument(
        "Table(" + std::string(tableName) + ") is not an allowed table.");
}

void EndpointAuthHelper::RequireChoicesAllowed(
    Transaction& transaction, std::string_view tableName) {
    for (const WebApp::ChoiceRule& rule : app_.GetChoiceRules(tableName)) {
        if (rule(*this, transaction)) {
            return;
        }
    }
    RequireTableAllowed(transaction, tableName);
}

bool EndpointAuthHelper::RequirePermission(
    Transaction& transaction,
    std::string_view permissionName,
    crow::response& resp) {
    if (!session_->IsLoggedIn()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return false;
    }
    try {
        if (!session_->ActiveUserHasPermission(transaction, permissionName)) {
            resp = ErrorResponse::NotAuthorized(
                "Missing required permission");
            return false;
        }
    } catch (const std::exception&) {
        // ActiveUserHasPermission throws when the named permission
        // hasn't been seeded yet (or any other DB issue). Fail closed
        // — don't leak the underlying message.
        resp = ErrorResponse::NotAuthorized(
            "Missing required permission");
        return false;
    }
    return true;
}

bool EndpointAuthHelper::RequireTableWriteAccess(
    Transaction& transaction,
    std::string_view tableName,
    crow::response& resp) {
    if (!session_->IsLoggedIn()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return false;
    }
    try {
        if (session_->IsAdmin(transaction)) {
            return true;
        }
        // Deliberately NOT IsTableAllowed: that unions the app's base public
        // read list with the grants, so it would let any logged-in user write
        // to every public table. Only the grants confer write access.
        for (const auto& t : GetPermissionGrantedTables(transaction)) {
            if (t == tableName) {
                return true;
            }
        }
    } catch (const std::exception&) {
        // Fail closed without leaking the underlying error, as
        // RequirePermission does.
        resp = ErrorResponse::NotAuthorized(
            "Not authorized to modify this table");
        return false;
    }
    resp = ErrorResponse::NotAuthorized("Not authorized to modify this table");
    return false;
}

bool EndpointAuthHelper::RequirePermissionsTableRule(
    Transaction& transaction,
    std::string_view tableName,
    TableWrite write,
    const Json::Value* rowValues,
    crow::response& resp) {
    if (tableName != DbSchema::kPermissionsTable) {
        return true;
    }
    const Json::Value* nameValue = nullptr;
    if (write == TableWrite::Update && rowValues != nullptr
        && !rowValues->HasChild(DbSchema::kPermissionsName, &nameValue)) {
        return true;
    }
    try {
        if (session_->IsLoggedIn() && session_->IsAdmin(transaction)) {
            return true;
        }
    } catch (const std::exception&) {
        // Fail closed, as RequireTableWriteAccess does.
    }
    resp = ErrorResponse::NotAuthorized(
        "Only an administrator adds, removes or renames a permission");
    return false;
}

bool EndpointAuthHelper::IsSupportSession(Transaction& transaction) {
    return session_->IsLoggedIn() &&
        TableHelpers::People(GetDatabaseHelper()).IsSupportPerson(
            transaction, session_->GetPersonId());
}

bool EndpointAuthHelper::RequireNotSupport(Transaction& transaction, crow::response& resp) {
    if (!IsSupportSession(transaction)) {
        return true;
    }
    resp = ErrorResponse::Create(ErrorCodes::kNotAuthorized, "Not available", 403,
        Console::kSupportCannotChange, {{"code", Console::kSupportCannotChangeCode}});
    return false;
}

bool EndpointAuthHelper::RequireSupportRule(
    Transaction& transaction,
    std::string_view tableName,
    TableWrite write,
    std::string_view columnName,
    std::string_view columnValue,
    const Json::Value* rowValues,
    crow::response& resp) {
    if (!Console::SupportMayWrite(tableName, write == TableWrite::Update, rowValues) &&
        !RequireNotSupport(transaction, resp)) {
        return false;
    }
    if (tableName != DbSchema::kPeopleTable) {
        return true;
    }
    const std::string email(DbSchema::kPeopleEmail);
    const Json::Value* newEmail = nullptr;
    if (rowValues != nullptr && rowValues->HasChild(email, &newEmail) &&
        newEmail->Is<std::string>() &&
        TableHelpers::IsSupportPersonEmail(newEmail->Get<std::string>())) {
        resp = ErrorResponse::NotAuthorized(
            "This address is the platform's support account's. Nobody else can have it.");
        return false;
    }
    if (write == TableWrite::Add) {
        return true;
    }
    const bool isSupportRow = columnName == email
        ? TableHelpers::IsSupportPersonEmail(columnValue)
        : !DbCrud::GetRowsByValuesWithOrderBy(transaction, GetDatabaseHelper(), tableName,
              {{std::string(columnName), std::string(columnValue)},
                  {email, std::string(TableHelpers::kSupportPersonEmail)}},
              DbSchema::kPeopleId, true).empty();
    if (!isSupportRow) {
        return true;
    }
    resp = ErrorResponse::NotAuthorized(
        "This is the platform's support account. It can't be changed or removed.");
    return false;
}

const TableHelpers::ColumnRedactionSet&
EndpointAuthHelper::GetColumnRedactions() const {
    return app_.GetColumnRedactions();
}
