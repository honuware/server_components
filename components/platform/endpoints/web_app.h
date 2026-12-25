#pragma once

#include <iostream>
#include <sstream>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>
#include <vector>
#include <crow.h>
#include <crow/middlewares/cors.h>
#include <crow/middlewares/cookie_parser.h>

#include "endpoints/web_app_types.h"
#include "endpoints/cloudfront_origin_guard.h"
#include "endpoints/tenant_resolution_guard.h"
#include "endpoints/csrf_guard.h"
#include "endpoints/security_headers.h"
#include "business_logic/branding/site_settings_cache.h"
#include "business_logic/tenancy/tenant_header.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/schema/database_info.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/admin_column_redactions.h"
#include "util/log_throttle.h"

namespace Secrets {

    class SecretsHelper;
    using SecretsHelperPtr = std::shared_ptr<SecretsHelper>;

}  // namespace Secrets {

namespace Mail {

    class MailHelper;
    using MailHelperPtr = std::shared_ptr<MailHelper>;
}

namespace Auth {

    class CookieManagerFactory;
    using CookieManagerFactoryPtr = std::shared_ptr<CookieManagerFactory>;

}

namespace Branding {

    class PageShellSource;

}  // namespace Branding

namespace PayPal {

    class ClientCache;

}  // namespace PayPal

namespace Tenancy {

    class TenantResolver;
    class TenantResourceRegistry;

}  // namespace Tenancy

class EndpointAuthHelper;

// Wraps the Crow application for production and testing purposes.
class WebApp {
public:
    // Phase 4.2 of the security review: CsrfGuard runs LAST in
    // before_handle order so it sees the parsed Cookie header set up
    // by crow::CookieParser. (It actually parses the raw Cookie
    // header itself, but order discipline is cheap insurance.)
    //
    // Phase 7.1 of the security review: SecurityHeaders is the LAST
    // entry — Crow runs after_handle in REVERSE declaration order,
    // so SecurityHeaders.after_handle fires FIRST, ensuring headers
    // land on the response before any other middleware mutates it.
    using AppType = crow::App<
        Endpoints::CloudFrontOriginGuard,
        Endpoints::TenantResolutionGuard,
        crow::CookieParser,
        crow::CORSHandler,
        Endpoints::CsrfGuard,
        Endpoints::SecurityHeaders>;

    WebApp(
        DatabaseHelper databaseHelper,
        std::string_view databaseName,
        DbSchema::DatabaseInfo databaseInfo,
        Secrets::SecretsHelperPtr secretsHelper,
        Mail::MailHelperPtr mailHelper,
        TransactionProviderPtr transactionProvider,
        Auth::CookieManagerFactoryPtr cookieManagerFactory,
        TableHelpers::ColumnRedactionSet columnRedactions = {});
    WebApp(const WebApp&) = delete;
    WebApp& operator=(const WebApp&) = delete;
    ~WebApp();

    // Accessors
    AppType& GetApp();
    DatabaseHelper GetDatabaseHelper() const;
    const std::string& GetDatabaseName() const;
    StringArray GetAllowedTables(Transaction& transaction) const;
    bool IsTableAllowed(
        Transaction& transaction, std::string_view tableName) const;
    DbSchema::DatabaseInfo GetDatabaseInfo() const;
    Secrets::SecretsHelperPtr GetSecretsHelper() const;
    Mail::MailHelperPtr GetMailHelper() const;
    TransactionProviderPtr GetTransactionProvider() const;
    Auth::CookieManagerFactoryPtr GetCookieManagerFactory() const;

    // Generic app-service registry (componentization Phase 1.6). The framework
    // WebApp is app-agnostic: app-specific services (e.g. the Square payment
    // client) are registered here by the app at startup via SetService<T> and
    // retrieved by type via GetService<T>. This keeps WebApp — and the framework
    // EndpointAuthHelper that wraps it — free of any app-specific service type.
    // The app-derived AppEndpointAuthHelper turns GetService<T>() into ergonomic
    // typed accessors (e.g. GetSquareClient()). GetService<T> returns nullptr
    // when no service of that type was registered.
    template <typename T>
    void SetService(std::shared_ptr<T> service) {
        services_[std::type_index(typeid(T))] = std::move(service);
    }

    template <typename T>
    std::shared_ptr<T> GetService() const {
        auto it = services_.find(std::type_index(typeid(T)));
        if (it == services_.end()) {
            return nullptr;
        }
        return std::static_pointer_cast<T>(it->second);
    }

    // Whether the caller may choose from a table's rows, for a form that points
    // at them.
    using ChoiceRule = std::function<bool(EndpointAuthHelper&, Transaction&)>;

    // Opens a table to /api/get_fk_options and /api/resolve_fk_display, which
    // give each row's ID and display text, for whoever `rule` says yes to. It
    // opens nothing else: a grant in admin_table_permissions would let them read
    // whole rows and change them too. A component calls it from its AddRoute,
    // beside the routes of the form. Every rule for a table is asked until one
    // says yes.
    void AddChoiceRule(std::string_view tableName, ChoiceRule rule);
    // The rules added for a table; empty when there are none.
    const std::vector<ChoiceRule>& GetChoiceRules(std::string_view tableName) const;

    // Phase 3.8: returns the canonical (table, column) redaction set
    // loaded once at startup. Endpoints that construct
    // DatabaseRESTHelper for read paths pass this through so the
    // helper can strip redacted columns at the JSON boundary.
    const TableHelpers::ColumnRedactionSet& GetColumnRedactions() const;

    // Multi-tenancy (tenancy plan Phase 2.3 / 3.1). Installed at startup: the
    // resolver maps a site key → TenantContext and the registry builds/caches the
    // per-tenant resources. Both are null until installed. Held as shared_ptr so
    // the framework need not know the concrete resolver/registry construction.
    //
    // SetTenantResolver is out-of-line (web_app_framework.cpp) because it ALSO
    // pushes the resolver + mode into the TenantResolutionGuard middleware, which
    // performs the request-edge resolution + failure short-circuit (Phase 3.2/3.3).
    // The stored resolver is read by EndpointAuthHelper::Initialize() to route a
    // successfully-admitted request to its tenant's resources.
    void SetTenantResolver(
        std::shared_ptr<Tenancy::TenantResolver> resolver,
        Tenancy::TenancyMode mode = Tenancy::TenancyMode::Fixed);
    Tenancy::TenancyMode GetTenancyMode() const { return tenancyMode_; }
    std::shared_ptr<Tenancy::TenantResolver> GetTenantResolver() const {
        return tenantResolver_;
    }
    void SetTenantResourceRegistry(
        std::shared_ptr<Tenancy::TenantResourceRegistry> registry);
    std::shared_ptr<Tenancy::TenantResourceRegistry> GetTenantResourceRegistry() const {
        return tenantRegistry_;
    }

    // Throttles EndpointAuthHelper's "request setup failed" log line to one a
    // minute. Owned here rather than in a static so its state lives exactly as
    // long as the server (and each test's WebApp starts fresh).
    Util::LogThrottle& GetRequestSetupLogThrottle() {
        return requestSetupLogThrottle_;
    }

    // Beta feedback 9.2 / 9.4: finished answers built from a site's public
    // settings (site_info, the page head). Per WebApp for the same reason.
    Branding::SiteSettingsCache& GetSiteSettingsCache() {
        return siteSettingsCache_;
    }

    // The PayPal clients the webhook endpoint asks, one per studio and mode, so
    // each one's access token lasts from one event to the next.
    PayPal::ClientCache& GetPayPalClientCache() {
        return *payPalClientCache_;
    }

    // Beta feedback 9.4: the UI build's index.html, which the page route fills
    // in. Null (the default, and local development) means there is no page
    // route: addresses outside /api/ get Crow's 404.
    void SetPageShellSource(std::shared_ptr<Branding::PageShellSource> source) {
        pageShellSource_ = std::move(source);
    }
    std::shared_ptr<Branding::PageShellSource> GetPageShellSource() const {
        return pageShellSource_;
    }

private:
    AppType app_;
    DatabaseHelper databaseHelper_;
    std::string databaseName_;
    DbSchema::DatabaseInfo databaseInfo_;
    Secrets::SecretsHelperPtr secretsHelper_;
    Mail::MailHelperPtr mailHelper_;
    TransactionProviderPtr transactionProvider_;
    Auth::CookieManagerFactoryPtr cookieManagerFactory_;
    TableHelpers::ColumnRedactionSet columnRedactions_;
    std::unordered_map<std::type_index, std::shared_ptr<void>> services_;
    std::map<std::string, std::vector<ChoiceRule>, std::less<>> choiceRules_;
    std::shared_ptr<Tenancy::TenantResolver> tenantResolver_;
    Tenancy::TenancyMode tenancyMode_ = Tenancy::TenancyMode::Fixed;
    std::shared_ptr<Tenancy::TenantResourceRegistry> tenantRegistry_;
    Util::LogThrottle requestSetupLogThrottle_{std::chrono::minutes(1)};
    Branding::SiteSettingsCache siteSettingsCache_;
    std::shared_ptr<PayPal::ClientCache> payPalClientCache_;
    std::shared_ptr<Branding::PageShellSource> pageShellSource_;
};

// Base class for registering an individual route.
// Users should create a class that derives from this class with
// a single instance and override AddRoute() to register their 
// route like:
//
// namespace {
//   class MyRoute : public RoutingBase {
//   public:
//     void AddRoute(WebApp* webApp) override {
//       CROW_ROUTE(webApp->GetApp(), ...
//     }
//   } g_routing;
// }  // namespace
class RoutingBase {
public:
    RoutingBase();
    RoutingBase(const RoutingBase&) = delete;
    RoutingBase& operator=(const RoutingBase&) = delete;
    virtual ~RoutingBase();

    // Put your Crow route here
    virtual void AddRoute(WebApp* webApp) = 0;

    // Call to register all the routes
    static void AddRoutes(WebApp& WebApp);

private:
    static void AddRouting(RoutingBase* routing);
};
