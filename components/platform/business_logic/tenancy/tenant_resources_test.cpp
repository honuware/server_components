#include "tenant_resources.h"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "tenant_context.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "sql_util/database_access/production_transaction_provider.h"
#include "sql_util/database_access/transaction.h"
#include "util/mail/mail_helper.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_at_rest.h"
#include "util/secrets/secrets_helper.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/scoped_environment.h"
#include "test/src/util/scratch_database.h"

namespace Tenancy {
namespace {

TenantContext MakeContext(
    int64_t tenantId, std::string_view siteKey,
    std::string_view databaseName, int64_t maxConnections = 1) {
    TenantContext context;
    context.tenantId = tenantId;
    context.siteKey = std::string(siteKey);
    context.databaseName = std::string(databaseName);
    context.status = "active";
    context.maxConnections = maxConnections;
    return context;
}

TEST(TenantResourcesTest, TenantTransactionProviderBoundToDatabaseAndMax) {
    // No connection is opened here — the pool is lazy — so a made-up database name
    // is fine; we only assert the provider is configured for it.
    TenantContext context = MakeContext(1, "acme", "honuware_acme", /*max=*/3);
    TransactionProviderPtr provider = MakeTenantTransactionProvider(context);

    auto pool = std::dynamic_pointer_cast<PooledTransactionProvider>(provider);
    ASSERT_NE(pool, nullptr);
    EXPECT_EQ(pool->GetDatabaseName(), "honuware_acme");
    EXPECT_EQ(pool->GetMaxConnections(), 3);
    EXPECT_EQ(pool->GetCreatedConnectionCount(), 0);  // still lazy
}

TEST(TenantResourcesTest, RegistryBuildsOnceAndCaches) {
    int factoryCalls = 0;
    TenantResourceRegistry registry([&](const TenantContext& context) {
        ++factoryCalls;
        auto resources = std::make_shared<TenantResources>();
        resources->context = context;
        return resources;
    });

    TenantContext context = MakeContext(7, "acme", "honuware_acme");
    TenantResourcesPtr first = registry.GetOrCreate(context);
    TenantResourcesPtr second = registry.GetOrCreate(context);

    EXPECT_EQ(first, second);       // same cached pointer
    EXPECT_EQ(factoryCalls, 1);     // built only once
    EXPECT_EQ(first->context.tenantId, 7);
}

TEST(TenantResourcesTest, RegistryDistinctTenantsGetDistinctResources) {
    TenantResourceRegistry registry([](const TenantContext& context) {
        auto resources = std::make_shared<TenantResources>();
        resources->context = context;
        return resources;
    });

    TenantResourcesPtr a = registry.GetOrCreate(MakeContext(1, "a", "honuware_a"));
    TenantResourcesPtr b = registry.GetOrCreate(MakeContext(2, "b", "honuware_b"));

    EXPECT_NE(a, b);
    EXPECT_EQ(a->context.databaseName, "honuware_a");
    EXPECT_EQ(b->context.databaseName, "honuware_b");
}

// An app-derived resources type carrying an app-specific field (mirrors the
// Phase 4.2 KnottyTenantResources adding a SquareClient).
struct DerivedTenantResources : TenantResources {
    int appMarker = 42;
};

// GetAll is what the health check walks to probe every tenant's pool.
TEST(TenantResourcesTest, RegistryGetAllListsEveryBuiltTenant) {
    TenantResourceRegistry registry([](const TenantContext& context) {
        auto resources = std::make_shared<TenantResources>();
        resources->context = context;
        return resources;
    });
    EXPECT_TRUE(registry.GetAll().empty());

    registry.GetOrCreate(MakeContext(1, "a", "honuware_a"));
    registry.GetOrCreate(MakeContext(2, "b", "honuware_b"));
    registry.GetOrCreate(MakeContext(1, "a", "honuware_a"));  // cached, not a third

    std::set<std::string> databases;
    for (const TenantResourcesPtr& resources : registry.GetAll()) {
        databases.insert(resources->context.databaseName);
    }
    EXPECT_EQ(databases, (std::set<std::string>{ "honuware_a", "honuware_b" }));
    EXPECT_EQ(registry.GetAll().size(), 2u);

    registry.Evict(1);
    ASSERT_EQ(registry.GetAll().size(), 1u);
    EXPECT_EQ(registry.GetAll()[0]->context.databaseName, "honuware_b");
}

TEST(TenantResourcesTest, RegistryCustomFactoryYieldsDerivedType) {
    TenantResourceRegistry registry([](const TenantContext& context) {
        auto resources = std::make_shared<DerivedTenantResources>();
        resources->context = context;
        return resources;  // upcast to TenantResourcesPtr
    });

    TenantResourcesPtr resources =
        registry.GetOrCreate(MakeContext(1, "a", "honuware_a"));
    auto derived = std::dynamic_pointer_cast<DerivedTenantResources>(resources);
    ASSERT_NE(derived, nullptr);
    EXPECT_EQ(derived->appMarker, 42);
}

TEST(TenantResourcesTest, RegistryEvictRebuildsOnNextGet) {
    int factoryCalls = 0;
    TenantResourceRegistry registry([&](const TenantContext& context) {
        ++factoryCalls;
        auto resources = std::make_shared<TenantResources>();
        resources->context = context;
        return resources;
    });

    TenantContext context = MakeContext(3, "c", "honuware_c");
    TenantResourcesPtr first = registry.GetOrCreate(context);
    registry.Evict(3);
    TenantResourcesPtr second = registry.GetOrCreate(context);

    EXPECT_NE(first, second);    // rebuilt after eviction
    EXPECT_EQ(factoryCalls, 2);
}

TEST(TenantResourcesTest, RegistryRebuildsWhenTheDatabaseOrTheConnectionsChange) {
    int built = 0;
    TenantResourceRegistry registry([&](const TenantContext&) {
        ++built;
        return std::make_shared<TenantResources>();  // a factory that keeps no context
    });
    const TenantResourcesPtr first = registry.GetOrCreate(MakeContext(7, "acme", "db_one"));
    EXPECT_EQ(registry.GetOrCreate(MakeContext(7, "acme", "db_one")), first);
    const TenantResourcesPtr moved = registry.GetOrCreate(MakeContext(7, "acme", "db_two"));
    EXPECT_NE(moved, first);
    const TenantResourcesPtr widened = registry.GetOrCreate(MakeContext(7, "acme", "db_two", 4));
    EXPECT_NE(widened, moved);
    EXPECT_EQ(built, 3);
    EXPECT_EQ(registry.GetAll().size(), 1u);
    EXPECT_EQ(first.use_count(), 1) << "only the request still running holds the old ones";
}

TEST(TenantResourcesTest, RegistryEvictsOnlyWhatIsStale) {
    TenantResourceRegistry registry(
        [](const TenantContext&) { return std::make_shared<TenantResources>(); });
    TenantContext context = MakeContext(7, "acme", "db_one");
    registry.EvictIfStale(context);  // nothing there
    const TenantResourcesPtr kept = registry.GetOrCreate(context);
    registry.EvictIfStale(context);
    EXPECT_EQ(registry.GetOrCreate(context), kept);
    registry.EvictIfStale(MakeContext(7, "acme", "db_one", 2));
    EXPECT_TRUE(registry.GetAll().empty());
    registry.GetOrCreate(context);
    context.status = "suspended";
    registry.EvictIfStale(context);
    EXPECT_TRUE(registry.GetAll().empty());
}

// Phase 8.4: with the override applied, both sites would be the one database it
// names, each showing the other's members.
TEST(TenantResourcesTest, TwoSitesReachTwoDatabasesWithTheNameOverrideSet) {
    const ScratchDatabase one("site_1");
    const ScratchDatabase two("site_2");
    one.Create();
    two.Create();
    ScopedEnvironment environment({{"HONUWARE_DB_NAME", "postgres"}});
    TenantResourceRegistry registry;
    const auto databaseOf = [](const TransactionProviderPtr& provider) {
        std::string name;
        provider->RunInTransaction([&](Transaction& transaction) {
            name = transaction.RunSqlStatementReturningOneValue("SELECT current_database()");
        });
        return name;
    };
    int64_t id = 0;
    for (const std::string& name : {one.Name(), two.Name()}) {
        const TenantResourcesPtr site = registry.GetOrCreate(MakeContext(++id, name, name));
        EXPECT_EQ(databaseOf(site->transactionProvider), name);
        EXPECT_EQ(site->databaseHelper->GetDatabaseName(), name);
        EXPECT_EQ(databaseOf(MakeProductionTransactionProvider(*site->databaseHelper)), name);

        // The factory that also makes the site's secrets, which a server uses.
        const TenantResourcesPtr withSecrets = MakeDefaultTenantResources(
            MakeContext(id, name, name), Secrets::MakeSecretsAtRest(/*isProd=*/false));
        EXPECT_EQ(databaseOf(withSecrets->transactionProvider), name);
        EXPECT_EQ(databaseOf(MakeProductionTransactionProvider(*withSecrets->databaseHelper)), name);
    }
}

TEST(TenantResourcesTest, DefaultFactoryBuildsUsableResourcesAgainstRealDb) {
    // The default framework factory opens a real connection, so point it at the
    // active test database.
    TestDatabaseUtil testDb;
    std::string dbName = testDb.GetDatabaseHelper().GetDatabaseName();
    TenantContext context = MakeContext(1, "test", dbName);

    TenantResourcesPtr resources = MakeDefaultTenantResources(context);
    ASSERT_NE(resources, nullptr);
    EXPECT_EQ(resources->context.databaseName, dbName);
    ASSERT_NE(resources->transactionProvider, nullptr);

    // The provider is usable end to end.
    bool ran = false;
    resources->transactionProvider->RunInTransaction(
        [&](Transaction&) { ran = true; });
    EXPECT_TRUE(ran);
}

TEST(TenantResourcesTest, SecretsAtRestFactoryBuildsUsableSecretsHelper) {
    // Phase 4.1: the secretsAtRest overload builds the tenant's own SecretsHelper.
    TestDatabaseUtil testDb;
    std::string dbName = testDb.GetDatabaseHelper().GetDatabaseName();
    TenantContext context = MakeContext(1, "test", dbName);

    Secrets::SecretsAtRestPtr secretsAtRest =
        Secrets::MakeSecretsAtRest(/*isProd=*/false);
    TenantResourcesPtr resources =
        MakeDefaultTenantResources(context, secretsAtRest);
    ASSERT_NE(resources, nullptr);
    ASSERT_NE(resources->secretsHelper, nullptr);

    // Usable: round-trips a secret through the tenant database inside the test's
    // aborted transaction, so nothing persists.
    testDb.RunInTransaction("phase41-secrets", [&](Transaction& transaction) {
        resources->secretsHelper->AddSecret(
            transaction, "phase41_key", "phase41_value");
        EXPECT_EQ(
            resources->secretsHelper->LookupSecret(transaction, "phase41_key"),
            "phase41_value");
    });
}

TEST(TenantResourcesTest, DefaultFactoryLeavesSecretsHelperNull) {
    // Without the secretsAtRest overload, secretsHelper stays null so
    // EndpointAuthHelper falls back to the global SecretsHelper.
    TestDatabaseUtil testDb;
    std::string dbName = testDb.GetDatabaseHelper().GetDatabaseName();
    TenantResourcesPtr resources =
        MakeDefaultTenantResources(MakeContext(1, "test", dbName));
    EXPECT_EQ(resources->secretsHelper, nullptr);
}

TEST(TenantResourcesTest, EnsureServicesBuildsMailHelperFromTenantSecretsOnce) {
    // Phase 4.3: EnsureServices builds the tenant MailHelper from its own secrets.
    TestDatabaseUtil testDb;
    std::string dbName = testDb.GetDatabaseHelper().GetDatabaseName();
    TenantContext context = MakeContext(1, "test", dbName);
    Secrets::SecretsAtRestPtr secretsAtRest =
        Secrets::MakeSecretsAtRest(/*isProd=*/false);
    TenantResourcesPtr resources =
        MakeDefaultTenantResources(context, secretsAtRest);
    EXPECT_EQ(resources->mailHelper, nullptr);  // not built yet

    Mail::MailHelperPtr built;
    testDb.RunInTransaction("ensure-services", [&](Transaction& transaction) {
        // Seed SMTP config so MakeMailHelper can read a valid port (aborted).
        resources->secretsHelper->AddSecret(
            transaction, Secrets::kMailServerName, "smtp.tenant.test");
        resources->secretsHelper->AddSecret(
            transaction, Secrets::kMailServerPort, "587");
        resources->secretsHelper->AddSecret(
            transaction, Secrets::kMailAppPassword, "pw");
        resources->secretsHelper->AddSecret(
            transaction, Secrets::kMailServerMethod, "tls");

        resources->EnsureServices(transaction);
        built = resources->mailHelper;
        ASSERT_NE(built, nullptr);

        // call_once: a second call does not rebuild.
        resources->EnsureServices(transaction);
        EXPECT_EQ(resources->mailHelper, built);
    });
}

TEST(TenantResourcesTest, EnsureServicesKeepsInjectedMailHelper) {
    // Phase 4.3: an injected mail helper (the test path) is left untouched — no
    // real SMTP build happens, so tests keep their recording double.
    TestDatabaseUtil testDb;
    std::string dbName = testDb.GetDatabaseHelper().GetDatabaseName();
    Secrets::SecretsAtRestPtr secretsAtRest =
        Secrets::MakeSecretsAtRest(/*isProd=*/false);
    TenantResourcesPtr resources = MakeDefaultTenantResources(
        MakeContext(1, "test", dbName), secretsAtRest);
    Mail::MailHelperPtr injected = Mail::Test::MakeTestMailHelper();
    resources->mailHelper = injected;

    testDb.RunInTransaction("ensure-injected", [&](Transaction& transaction) {
        resources->EnsureServices(transaction);
    });
    EXPECT_EQ(resources->mailHelper, injected);  // unchanged
}

}  // namespace
}  // namespace Tenancy
