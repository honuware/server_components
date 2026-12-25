#pragma once

#include <optional>
#include <stdexcept>
#include <string_view>

#include <crow.h>
#include "web_app.h"
#include "business_logic/auth/session.h"
#include "business_logic/tenancy/tenant_context.h"
#include "business_logic/tenancy/tenant_resources.h"

namespace Auth {

    class CookieManager;
    using CookieManagerPtr = std::shared_ptr<CookieManager>;

}

namespace Json {
    struct Value;
}

// Thrown by EndpointAuthHelper::RequireTableAllowed when a signed-out caller
// asks for a table that signing in might open. An endpoint catches it ahead of
// its std::exception handler and answers ErrorResponse::NotAuthenticated (401),
// which is what lets the SPA restore a session that ran out mid-visit.
class LoginRequiredError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Helper class for endpoint authentication related utilities.
// (Initial implementation minimal; can be expanded later.)
class EndpointAuthHelper {
public:
    EndpointAuthHelper(
        WebApp& app,
        const crow::request& req,
        crow::response& res);
    EndpointAuthHelper(const EndpointAuthHelper&) = delete;
    EndpointAuthHelper& operator=(const EndpointAuthHelper&) = delete;
    ~EndpointAuthHelper() = default;

    void Initialize(); // Placeholder

    // Beta feedback 9.4: resolves the tenant and nothing else, for the page
    // route. A page is cached publicly (CloudFront, 60 s), so it must not read
    // the session cookie, and must never answer with a Set-Cookie of its own
    // (Initialize clears an expired session cookie, for example).
    void InitializeTenantOnly();

    // Accessors to underlying objects
    WebApp& App();
    const crow::request& Request() const;
    crow::response& Response();
    Auth::Session& GetSession();

    // Multi-tenancy (tenancy plan Phase 3.2). After Initialize() has resolved the
    // request's tenant (via the resolver installed on WebApp), these return that
    // tenant's identity + resources; before resolution — or when no tenancy is
    // wired — GetTenantResources() is null and GetTenantContext() is the default
    // (tenantId 0). The request-edge failure short-circuit for unknown/suspended
    // sites is handled upstream by TenantResolutionGuard, so by the time an
    // endpoint runs, resolution has already succeeded (or tenancy is inert).
    const Tenancy::TenantContext& GetTenantContext() const;
    Tenancy::TenantResourcesPtr GetTenantResources() const;

    // Convenience accessors delegating to WebApp
    DbSchema::DatabaseInfo GetDatabaseInfo() const;
    Secrets::SecretsHelperPtr GetSecretsHelper() const;
    Mail::MailHelperPtr GetMailHelper() const;
    TransactionProviderPtr GetTransactionProvider() const;
    DatabaseHelper GetDatabaseHelper() const;
    Auth::CookieManagerPtr GetCookieManager() const;
    // Phase 3.8 of the security review: see WebApp::GetColumnRedactions.
    const TableHelpers::ColumnRedactionSet& GetColumnRedactions() const;

    // Componentization Phase 1.6: generic passthrough to WebApp's app-service
    // registry. The framework façade stays app-agnostic; app-specific typed
    // accessors (e.g. GetSquareClient()) live on the app-derived
    // AppEndpointAuthHelper, which is implemented on top of this. Returns
    // nullptr when no service of type T was registered.
    template <typename T>
    std::shared_ptr<T> GetService() const {
        return app_.GetService<T>();
    }

    // Database helpers
    const std::string& GetDatabaseName() const;
    StringArray GetAllowedTables(Transaction& transaction);
    bool IsTableAllowed(
        Transaction& transaction, std::string_view tableName);

    // Beta feedback 11.11: the generic read endpoints' gate. Returns when the
    // caller may read the table. Otherwise throws LoginRequiredError (→ 401)
    // when nobody is signed in, so a session that ran out is restored rather
    // than reported as a bad request; and std::invalid_argument
    // "Table(<name>) is not an allowed table." (→ 400) when the signed-in
    // caller simply has no access to it.
    void RequireTableAllowed(
        Transaction& transaction, std::string_view tableName);

    // The gate for the two endpoints a form's picker calls. Returns when the
    // caller may read the table, or when a rule added with
    // WebApp::AddChoiceRule lets them choose from it. Otherwise throws what
    // RequireTableAllowed does. Never use it where more than a row's ID and
    // display text is sent.
    void RequireChoicesAllowed(
        Transaction& transaction, std::string_view tableName);

    // Phase 3.6 of the security review: convenience gate for endpoints
    // that need a specific permission (e.g. /api/staff/* requires
    // `staff_access`). Returns true on allow. On false, writes the
    // appropriate error to the response and the caller should bail.
    // The two-step response matters: 401 if not logged in (SPA
    // redirects to login); 403 if logged in but missing the
    // permission.
    bool RequirePermission(
        Transaction& transaction,
        std::string_view permissionName,
        crow::response& resp);

    // Gate for endpoints that WRITE table-scoped data on behalf of whoever
    // administers that table — currently the generic photo upload/delete
    // endpoints. True for an admin, and for a non-admin whose permissions grant
    // the table through `admin_table_permissions`. 401 when not logged in, 403
    // otherwise; the caller bails on false.
    //
    // NOT the same question as IsTableAllowed. That one answers "may this
    // caller READ this table", and its allow-list is the union of the app's
    // BASE PUBLIC tables and the per-permission grants. Using it here would let
    // any logged-in user write to every base-allowed table. This checks the
    // grants half only.
    bool RequireTableWriteAccess(
        Transaction& transaction,
        std::string_view tableName,
        crow::response& resp);

    // Beta feedback 12.2: every permission check finds its permission by
    // NAME. A non-admin granted the permissions table (an app may grant it so
    // a page can mark tiers "offered for pricing") could otherwise rename their
    // own permission to "admin_portal", or delete a permission and add it back
    // as theirs. So on that table only an admin adds, removes or renames; a
    // grantee may still change the other columns. True for every other table.
    // The generic writes call it after RequireTableWriteAccess.
    enum class TableWrite { Add, Update, Delete };
    bool RequirePermissionsTableRule(
        Transaction& transaction,
        std::string_view tableName,
        TableWrite write,
        const Json::Value* rowValues,
        crow::response& resp);

    // Multi-tenant Phase 12: whether this is one of the platform's operators, with
    // the site open as support. They have administrator rights here, and may not
    // change passwords, roles or payment keys (business_logic/console/support_rules.h).
    bool IsSupportSession(Transaction& transaction);
    // For a route that changes one of those, after its own sign-in and permission
    // checks: false, with 403 "support_cannot_change" written, in a support session.
    bool RequireNotSupport(Transaction& transaction, crow::response& resp);
    // The same for the generic table writes, by the table and columns. It also
    // keeps everyone, the site's own administrators included, from changing or
    // removing the support person's row: with another address it would be an
    // administrator's account that someone can sign in to. Nor may anyone give a
    // row support's address, which would make it that person. `columnName` and
    // `columnValue` find the rows of an update or a delete.
    bool RequireSupportRule(
        Transaction& transaction,
        std::string_view tableName,
        TableWrite write,
        std::string_view columnName,
        std::string_view columnValue,
        const Json::Value* rowValues,
        crow::response& resp);

private:
    // Tables granted to the current user through admin_table_permissions
    // (empty for an anonymous caller). Admin-ness is NOT considered here —
    // callers handle that themselves, because "admin" means all admin tables
    // rather than a grant list.
    StringArray GetPermissionGrantedTables(Transaction& transaction);

    // Resolves the request's tenant (from the resolver on WebApp + the
    // X-Honuware-Site header), builds/caches its resources, and (re)binds the
    // session to the effective database. Called at the top of Initialize().
    void ResolveTenant();

    // Writes the "request setup failed" line for an error Initialize()
    // swallows, at most once a minute (WebApp::GetRequestSetupLogThrottle).
    void LogRequestSetupFailure(std::string_view what);

    WebApp& app_;
    const crow::request& request_;
    crow::response& response_;
    // Constructed against the effective (tenant or global) database in
    // ResolveTenant(); optional only so it can be rebound once the tenant is
    // known. Always populated before any handler touches it.
    std::optional<Auth::Session> session_;
    Auth::CookieManagerPtr cookieManager_;
    Tenancy::TenantContext tenantContext_;
    Tenancy::TenantResourcesPtr tenantResources_;
};