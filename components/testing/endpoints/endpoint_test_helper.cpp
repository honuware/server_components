#include "endpoint_test_helper.h"

#include <optional>

#include "endpoints/web_app.h"
#include "business_logic/auth/person.h"
#include "db_schema/people.h"
#include "db_schema/permissions.h"
#include "db_schema/roles.h"
#include "sql_util/table_helpers/people.h"
#include "util/secrets/secret_keys.h"
#include "sql_util/table_helpers/admin_column_redactions.h"
#include "sql_util/table_helpers/allowed_tables.h"
#include "sql_util/table_helpers/admin_top_level_tables.h"
#include "sql_util/table_helpers/admin_nested_tables.h"
#include "sql_util/table_helpers/admin_table_permissions.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/role_permissions.h"
#include "sql_util/table_helpers/roles.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/mail/mail_helper_test_util.h"
#include "test/src/util/test_transaction_provider.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/tenancy/tenant_header.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/tenants.h"
#include "sql_util/table_helpers/tenants.h"
#include "util/square/square_client_test_util.h"

namespace {

// Phase 3.8 of the security review: tests that want to exercise the
// JSON-boundary redaction populate the admin_column_redactions table
// BEFORE constructing EndpointTestHelper. The helper snapshots the
// table contents into the WebApp at construction time. Tests that
// don't insert redaction rows get an empty set — which preserves the
// pre-3.8 behavior of every existing endpoint test.
TableHelpers::ColumnRedactionSet LoadRedactionsAtTestStartup(
    Transaction& transaction, DatabaseHelper databaseHelper) {
    TableHelpers::AdminColumnRedactions helper(databaseHelper);
    return helper.LoadColumnRedactionSet(transaction);
}

// Tenancy plan Phase 3.4: a tenant-resource factory that returns resources backed
// by the test's own transaction provider + database. The production factory would
// open a fresh pooled connection per tenant, which would escape the test's aborted
// transaction; this keeps every resolved tenant on the SAME test transaction so
// rollback still cleans everything up and existing endpoint tests are unaffected.
Tenancy::TenantResourceRegistry::Factory MakeTestTenantResourceFactory(
    TransactionProviderPtr provider,
    DatabaseHelper databaseHelper,
    Secrets::SecretsHelperPtr secretsHelper,
    Mail::MailHelperPtr mailHelper) {
    return [provider, databaseHelper, secretsHelper, mailHelper](
               const Tenancy::TenantContext& context) {
        auto resources = std::make_shared<Tenancy::TenantResources>();
        resources->context = context;
        resources->databaseHelper = databaseHelper;
        resources->transactionProvider = provider;
        // Phase 4.1/4.3: inject the test doubles so per-request GetSecretsHelper()
        // / GetMailHelper() resolve to them (matching the WebApp globals) and
        // EnsureServices() finds mail already set and skips the real SMTP build.
        resources->secretsHelper = secretsHelper;
        resources->mailHelper = mailHelper;
        return resources;
    };
}

// Runs each of the endpoint's transactions in a savepoint of the test's own, so
// one that fails is undone by itself and the ones before it are kept, as they
// are when each really is a transaction.
class SavepointTransactionProvider : public TransactionProvider {
public:
    explicit SavepointTransactionProvider(TransactionProviderPtr inner)
        : inner_(std::move(inner)) {}

    void RunInTransaction(DatabaseFunc databaseFunc) override {
        inner_->RunInTransaction([&](Transaction& transaction) {
            transaction.RunSqlStatement("SAVEPOINT endpoint_transaction");
            try {
                databaseFunc(transaction);
            } catch (...) {
                transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT endpoint_transaction");
                throw;
            }
            transaction.RunSqlStatement("RELEASE SAVEPOINT endpoint_transaction");
        });
    }

private:
    TransactionProviderPtr inner_;
};

}  // namespace

EndpointTestHelper::EndpointTestHelper(
    Transaction& transaction, TestDatabaseUtil& testDatabaseUtil)
    : testDatabaseUtil_(testDatabaseUtil),
      secretsHelper_(Secrets::Test::MakeTestSecretsHelper()),
      mailHelper_(Mail::Test::MakeTestMailHelper()),
      cookieManagerTest_(Auth::Test::MakeCookieManagerTest()),
      squareClient_(Square::Test::MakeTestSquareClient()),
      testTransactionProvider_(MakeTestTransactionProvider(transaction)),
      webApp_(
          testDatabaseUtil.GetDatabaseHelper(),
          testDatabaseUtil.GetDatabaseInfo().GetDatabaseName(),
          testDatabaseUtil.GetDatabaseInfo(),
          secretsHelper_,
          mailHelper_,
          testTransactionProvider_,
          Auth::Test::MakeTestCookieManagerFactory(cookieManagerTest_),
          LoadRedactionsAtTestStartup(
              transaction, testDatabaseUtil.GetDatabaseHelper()))
{
    // Componentization Phase 1.6: register the (test) Square client in WebApp's
    // generic service registry under the BASE Square::SquareClient type, so
    // AppEndpointAuthHelper::GetSquareClient() (which looks it up by base type)
    // resolves to this test double. Mirrors main.cpp's production registration.
    webApp_.SetService<Square::SquareClient>(squareClient_);

    // NOTE: this reusable helper only collects already-registered routes. The
    // app-side test main (test/src/main.cpp) is responsible for anchoring the app
    // endpoint registration TU into the link (Endpoints::RegisterAllEndpoints),
    // so this helper carries no dependency on any particular app's endpoint set.
    RoutingBase::AddRoutes(webApp_);

    // Phase 4.2 of the security review: turn CsrfGuard off by default
    // for endpoint tests. Existing endpoint tests post to
    // /api/<route> with synthesized session cookies but no matching
    // X-CSRF-Token; making them all also build a CSRF token would be
    // a 80+ file churn for no test-quality gain. The dedicated
    // csrf_guard_test.cpp re-enables the guard explicitly to cover
    // the enforcement behavior.
    webApp_.GetApp().get_middleware<Endpoints::CsrfGuard>()
        .SetEnabled(false);

    // Phase 7.1 of the security review: turn SecurityHeaders off by
    // default for endpoint tests so existing tests that assert on
    // exact response shape (raw bodies, header counts) don't break
    // on the X-Content-Type-Options / Referrer-Policy / etc. that
    // would now ride along on every response. The dedicated
    // security_headers_test.cpp re-enables it.
    webApp_.GetApp().get_middleware<Endpoints::SecurityHeaders>()
        .SetEnabled(false);

    // Tenancy plan Phase 3.4: install a default FIXED tenant over the test
    // database so every existing endpoint test resolves + routes with zero edits.
    // Tests send no X-Honuware-Site header, so FixedTenantResolver admits them via
    // its empty-key path; TenantResolutionGuard passes them through untouched and
    // EndpointAuthHelper routes them to the test-transaction-backed resources —
    // identical behavior to the pre-tenancy global provider.
    {
        Tenancy::TenantContext context;
        context.tenantId = 1;
        context.siteKey = std::string(kDefaultTestSiteKey);
        context.databaseName =
            testDatabaseUtil_.GetDatabaseHelper().GetDatabaseName();
        context.status = std::string(DbSchema::kTenantStatusActive);
        context.maxConnections = 1;

        webApp_.SetTenantResourceRegistry(
            std::make_shared<Tenancy::TenantResourceRegistry>(
                MakeTestTenantResourceFactory(
                    testTransactionProvider_,
                    testDatabaseUtil_.GetDatabaseHelper(),
                    secretsHelper_,
                    mailHelper_)));
        webApp_.SetTenantResolver(
            std::make_shared<Tenancy::FixedTenantResolver>(context),
            Tenancy::TenancyMode::Fixed);
    }
}

EndpointTestHelper::ControlTenants EndpointTestHelper::InstallControlModeTenants(
    Transaction& transaction,
    std::string_view siteKeyA,
    std::string_view siteKeyB) {
    DatabaseHelper databaseHelper = testDatabaseUtil_.GetDatabaseHelper();
    const std::string testDbName = databaseHelper.GetDatabaseName();

    // Seed two tenant rows in the test schema's `tenants` table. Both route to the
    // test database via the test-resource factory (below), which ignores
    // context.databaseName — but the `tenants.database_name` column is UNIQUE, so
    // each row carries a distinct placeholder name derived from its site key. This
    // is the cheap same-physical-DB routing default (Q5); real cross-database
    // isolation is the separate second-DB smoke suite. Phase 1 composed the control
    // tables into the test schema, so TableHelpers::Tenants + the
    // ControlDbTenantResolver both operate over the test transaction.
    TableHelpers::Tenants tenants(databaseHelper);
    auto insertTenant = [&](std::string_view siteKey) {
        TableHelpers::TenantRow row;
        row.siteKey = std::string(siteKey);
        row.databaseName = testDbName + "__" + std::string(siteKey);
        row.displayName = std::string(siteKey);
        row.status = std::string(DbSchema::kTenantStatusActive);
        row.maxConnections = 1;
        tenants.Insert(transaction, row);
    };
    insertTenant(siteKeyA);
    insertTenant(siteKeyB);

    webApp_.SetTenantResourceRegistry(
        std::make_shared<Tenancy::TenantResourceRegistry>(
            MakeTestTenantResourceFactory(
                testTransactionProvider_, databaseHelper, secretsHelper_,
                mailHelper_)));
    webApp_.SetTenantResolver(
        std::make_shared<Tenancy::ControlDbTenantResolver>(
            testTransactionProvider_, databaseHelper),
        Tenancy::TenancyMode::Control);

    ControlTenants result;
    std::shared_ptr<Tenancy::TenantResolver> resolver = webApp_.GetTenantResolver();
    std::optional<Tenancy::TenantContext> resolvedA = resolver->Resolve(siteKeyA);
    std::optional<Tenancy::TenantContext> resolvedB = resolver->Resolve(siteKeyB);
    if (resolvedA.has_value()) result.a = *resolvedA;
    if (resolvedB.has_value()) result.b = *resolvedB;
    return result;
}

EndpointTestHelper::~EndpointTestHelper() {
}

void EndpointTestHelper::UseDatabaseSecrets(Transaction& transaction) {
    DatabaseHelper databaseHelper = testDatabaseUtil_.GetDatabaseHelper();
    Secrets::SecretsHelperPtr databaseSecrets =
        Secrets::MakeSecretsHelper(databaseHelper);
    secretsHelper_->ForEachSecretTest(
        [&](const std::string& name, const std::string& value) {
            databaseSecrets->AddSecret(transaction, name, value);
        });

    Tenancy::TenantContext context;
    context.tenantId = 1;
    context.siteKey = std::string(kDefaultTestSiteKey);
    context.databaseName = databaseHelper.GetDatabaseName();
    context.status = std::string(DbSchema::kTenantStatusActive);
    context.maxConnections = 1;
    webApp_.SetTenantResourceRegistry(
        std::make_shared<Tenancy::TenantResourceRegistry>(
            MakeTestTenantResourceFactory(
                testTransactionProvider_, databaseHelper, databaseSecrets,
                mailHelper_)));
    webApp_.SetTenantResolver(
        std::make_shared<Tenancy::FixedTenantResolver>(context),
        Tenancy::TenancyMode::Fixed);
}

WebApp& EndpointTestHelper::GetWebApp() {
    return webApp_;
}

void EndpointTestHelper::KeepEachTransactionApart() {
    Tenancy::TenantResourcesPtr resources =
        webApp_.GetTenantResourceRegistry()->GetOrCreate(
            webApp_.GetTenantResolver()->Resolve(kDefaultTestSiteKey).value());
    resources->transactionProvider =
        std::make_shared<SavepointTransactionProvider>(resources->transactionProvider);
}

void EndpointTestHelper::AddAllowedTable(Transaction& transaction, std::string_view allowedTable) {
    TableHelpers::AllowedTables allowedTables(testDatabaseUtil_.GetDatabaseHelper());
    allowedTables.AddAllowedTable(transaction, allowedTable);
}

void EndpointTestHelper::AddAdminTopLevelTable(Transaction& transaction, std::string_view tableName) {
    TableHelpers::AdminTopLevelTables adminTopLevelTables(testDatabaseUtil_.GetDatabaseHelper());
    adminTopLevelTables.AddAdminTopLevelTable(transaction, tableName);
}

void EndpointTestHelper::AddAdminNestedTable(Transaction& transaction, std::string_view tableName) {
    TableHelpers::AdminNestedTables adminNestedTables(testDatabaseUtil_.GetDatabaseHelper());
    adminNestedTables.AddAdminNestedTable(transaction, tableName);
}

void EndpointTestHelper::AddAdminTablePermission(
    Transaction& transaction,
    std::string_view tableName,
    int64_t permissionId) {
    TableHelpers::AdminTablePermissions atp(testDatabaseUtil_.GetDatabaseHelper());
    atp.AddAdminTablePermission(transaction, tableName, permissionId);
}

void EndpointTestHelper::GrantPermissionToPerson(
    Transaction& transaction,
    int64_t personId,
    std::string_view permissionName) {
    // Phase 3.6 of the security review. Path: create the named
    // permission (or look it up if the test already added it),
    // create a per-permission role, link role -> permission, and
    // assign the role to the person. Tests run in their own
    // transaction so this state is rolled back at the end.
    auto db = testDatabaseUtil_.GetDatabaseHelper();
    TableHelpers::Permissions permissions(db);
    int64_t permissionId = 0;
    try {
        KeyValueTable existing = permissions.GetPermission(
            transaction, permissionName);
        permissionId = std::stoll(
            existing.at(std::string(DbSchema::kPermissionsId)));
    } catch (const std::exception&) {
        permissionId = permissions.AddPermission(
            transaction, permissionName,
            "Test-granted permission");
    }

    TableHelpers::Roles roles(db);
    std::string roleName = "test_" + std::string(permissionName);
    int64_t roleId = roles.AddRole(
        transaction, roleName, "Test role for " + std::string(permissionName));

    TableHelpers::RolePermissions rolePermissions(db);
    rolePermissions.AddRolePermission(transaction, roleId, permissionId);

    TableHelpers::RoleAssignments roleAssignments(db);
    roleAssignments.AddRoleAssignment(transaction, personId, roleId);
}

int64_t EndpointTestHelper::SignInAsNewPerson(
    Transaction& transaction, std::string_view email) {
    auto db = testDatabaseUtil_.GetDatabaseHelper();
    secretsHelper_->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(15LL * 60LL * 1000000LL));

    Auth::PersonHelper personHelper(db);
    Auth::PersonInfo info{ std::string(email), "Signed", "In" };
    personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");
    std::string sessionToken;
    if (!personHelper.CreateSessionToken(
            transaction, secretsHelper_, info.email, sessionToken)) {
        throw std::runtime_error("SignInAsNewPerson: no session for " + info.email);
    }

    TableHelpers::Roles roles(db);
    try {
        roles.GetRole(transaction, DbSchema::kRoleNameAdmin);
    } catch (const std::exception&) {
        roles.AddRole(transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator");
    }

    Auth::CookieProperties cookieProperties;
    cookieProperties.path = "/";
    cookieProperties.sameSite = Auth::CookieSameSitePolicy::None;
    cookieManagerTest_->SetCookie("session_token", sessionToken, cookieProperties);

    TableHelpers::People people(db);
    KeyValueTable person = people.LookupPersonByEmail(transaction, info.email);
    return std::stoll(person.at(std::string(DbSchema::kPeopleId)));
}

Secrets::Test::SecretsHelperTestPtr EndpointTestHelper::GetSecretsHelper() const {
    return secretsHelper_;
}

Mail::Test::TestMailHelperPtr EndpointTestHelper::GetMailHelper() const {
    return mailHelper_;
}

Auth::Test::CookieManagerTestPtr EndpointTestHelper::GetCookieManagerTest() const {
    return cookieManagerTest_;
}

Square::Test::TestSquareClientPtr EndpointTestHelper::GetSquareClient() const {
    return squareClient_;
}
