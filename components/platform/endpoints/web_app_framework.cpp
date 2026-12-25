// Phase 2.3 (SG8): the framework WebApp + RoutingBase implementation. This is
// the app-agnostic web core — it knows nothing about any specific endpoint. It
// ships in honuware_platform. The app endpoint *registration* table (the g_*
// references that force MSVC / GNU ld to retain each endpoint translation unit)
// lives separately in web_app.cpp (knotty_yoga_core), which references app
// endpoints and therefore cannot live in the framework layer.
#include "web_app.h"

#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "util/paypal/paypal_client_cache.h"
#include "util/types.h"
#include "sql_util/table_helpers/allowed_tables.h"

WebApp::WebApp(
    DatabaseHelper databaseHelper,
    std::string_view databaseName,
    DbSchema::DatabaseInfo databaseInfo,
    Secrets::SecretsHelperPtr secretsHelper,
    Mail::MailHelperPtr mailHelper,
    TransactionProviderPtr transactionProvider,
    Auth::CookieManagerFactoryPtr cookieManagerFactory,
    TableHelpers::ColumnRedactionSet columnRedactions /* = {} */)
: databaseHelper_(databaseHelper),
  databaseName_(databaseName),
  databaseInfo_(databaseInfo),
  secretsHelper_(secretsHelper),
  mailHelper_(mailHelper),
  transactionProvider_(transactionProvider),
  cookieManagerFactory_(cookieManagerFactory),
  columnRedactions_(std::move(columnRedactions)),
  payPalClientCache_(std::make_shared<PayPal::ClientCache>())
{
}

WebApp::~WebApp() {
    // A turn still running uses the tenants and the services, and answers through
    // the server: all of them members, destroyed after this body.
    if (auto pool = GetService<Assistant::AssistantWorkerPool>()) {
        pool->Shutdown();
    }
}

WebApp::AppType& WebApp::GetApp() {
    return app_;
}

DatabaseHelper WebApp::GetDatabaseHelper() const {
    return databaseHelper_;
}

const std::string& WebApp::GetDatabaseName() const {
    return databaseName_;
}

StringArray WebApp::GetAllowedTables(Transaction& transaction) const {
    TableHelpers::AllowedTables allowedTables(databaseHelper_);
    return allowedTables.GetAllowedTables(transaction);
}

bool WebApp::IsTableAllowed(
    Transaction& transaction, std::string_view tableName) const {
    StringSet allowedTables =
        StringSetFromStringArray(GetAllowedTables(transaction));
    return SetContains(allowedTables, tableName);
}

DbSchema::DatabaseInfo WebApp::GetDatabaseInfo() const {
    return databaseInfo_;
}

Secrets::SecretsHelperPtr WebApp::GetSecretsHelper() const {
    return secretsHelper_;
}

Mail::MailHelperPtr WebApp::GetMailHelper() const {
    return mailHelper_;
}

TransactionProviderPtr WebApp::GetTransactionProvider() const {
    return transactionProvider_;
}

Auth::CookieManagerFactoryPtr WebApp::GetCookieManagerFactory() const {
    return cookieManagerFactory_;
}

void WebApp::AddChoiceRule(std::string_view tableName, ChoiceRule rule) {
    choiceRules_[std::string(tableName)].push_back(std::move(rule));
}

const std::vector<WebApp::ChoiceRule>& WebApp::GetChoiceRules(
    std::string_view tableName) const {
    static const std::vector<ChoiceRule> none;
    const auto found = choiceRules_.find(tableName);
    return found == choiceRules_.end() ? none : found->second;
}

const TableHelpers::ColumnRedactionSet& WebApp::GetColumnRedactions() const {
    return columnRedactions_;
}

void WebApp::SetTenantResolver(
    std::shared_ptr<Tenancy::TenantResolver> resolver,
    Tenancy::TenancyMode mode) {
    tenantResolver_ = resolver;
    tenancyMode_ = mode;
    // Feed the request-edge middleware too, so a single call from the composition
    // root installs both the stored resolver (read by EndpointAuthHelper) and the
    // guard that rejects misdirected requests before any handler runs (Phase 3.2).
    app_.get_middleware<Endpoints::TenantResolutionGuard>().SetResolver(
        std::move(resolver), mode);
}

void WebApp::SetTenantResourceRegistry(
    std::shared_ptr<Tenancy::TenantResourceRegistry> registry) {
    tenantRegistry_ = registry;
    app_.get_middleware<Endpoints::TenantResolutionGuard>().SetResourceRegistry(
        std::move(registry));
}

// Private routing helpers
namespace {

    std::list<RoutingBase*>& RoutingList() {
        static std::list<RoutingBase*> routingList;
        return routingList;
    }

}  // namespace

RoutingBase::RoutingBase() {
    RoutingList().push_back(this);
}

RoutingBase::~RoutingBase() {
}

void RoutingBase::AddRoutes(WebApp& webApp) {
    for (RoutingBase* routing : RoutingList()) {
        routing->AddRoute(&webApp);
    }
    //Used to make sure all the route handlers are in order.
    webApp.GetApp().validate();
}

void RoutingBase::AddRouting(RoutingBase* routing) {
    RoutingList().push_back(routing);
}
