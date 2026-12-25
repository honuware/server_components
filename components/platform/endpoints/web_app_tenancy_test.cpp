#include "web_app.h"

#include <memory>

#include <crow.h>
#include <gtest/gtest.h>

#include "endpoints/endpoint_test_helper.h"
#include "business_logic/tenancy/tenant_context.h"
#include "business_logic/tenancy/tenant_header.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/tenants.h"
#include "endpoints/tenant_resolution_guard.h"
#include "test/src/util/database_test_helper.h"

namespace {

TEST(WebAppTenancyTest, ReturnsInstalledResolverAndRegistry) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "WebAppTenancyTest.ReturnsInstalledResolverAndRegistry",
        [&](Transaction& transaction) {
            EndpointTestHelper endpointHelper(transaction, testDb);
            WebApp& webApp = endpointHelper.GetWebApp();

            // EndpointTestHelper installs a default fixed tenant (Phase 3.4), so
            // both are present after construction.
            EXPECT_NE(webApp.GetTenantResolver(), nullptr);
            EXPECT_NE(webApp.GetTenantResourceRegistry(), nullptr);

            // Installing new ones replaces the defaults; the getters return them.
            Tenancy::TenantContext context;
            context.tenantId = 1;
            context.siteKey = "knotty";
            context.databaseName = "knottyyoga";
            context.status = "active";
            std::shared_ptr<Tenancy::TenantResolver> resolver =
                std::make_shared<Tenancy::FixedTenantResolver>(context);
            std::shared_ptr<Tenancy::TenantResourceRegistry> registry =
                std::make_shared<Tenancy::TenantResourceRegistry>();

            webApp.SetTenantResolver(resolver, Tenancy::TenancyMode::Fixed);
            webApp.SetTenantResourceRegistry(registry);

            EXPECT_EQ(webApp.GetTenantResolver(), resolver);
            EXPECT_EQ(webApp.GetTenantResourceRegistry(), registry);
        });
}

TEST(WebAppTenancyTest, SaysWhichModeTheResolverWasInstalledIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WebAppTenancyMode", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& webApp = endpointHelper.GetWebApp();
        EXPECT_EQ(webApp.GetTenancyMode(), Tenancy::TenancyMode::Fixed);
        const auto resolver =
            std::make_shared<Tenancy::FixedTenantResolver>(Tenancy::TenantContext{});
        webApp.SetTenantResolver(resolver, Tenancy::TenancyMode::Control);
        EXPECT_EQ(webApp.GetTenancyMode(), Tenancy::TenancyMode::Control);
        webApp.SetTenantResolver(resolver);
        EXPECT_EQ(webApp.GetTenancyMode(), Tenancy::TenancyMode::Fixed);
    });
}

// The guard refuses a suspended site before any handler runs, so nothing after it
// would drop the site's connections.
TEST(WebAppTenancyTest, TheGuardDropsASuspendedSitesResourcesFromTheInstalledRegistry) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WebAppTenancyGuardRegistry", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& webApp = endpointHelper.GetWebApp();
        Tenancy::TenantContext context;
        context.tenantId = 1;
        context.siteKey = "acme";
        context.databaseName = "acme_db";
        context.status = std::string(DbSchema::kTenantStatusActive);
        context.maxConnections = 1;
        const auto registry = std::make_shared<Tenancy::TenantResourceRegistry>(
            [](const Tenancy::TenantContext&) {
                return std::make_shared<Tenancy::TenantResources>();
            });
        registry->GetOrCreate(context);
        context.status = std::string(DbSchema::kTenantStatusSuspended);
        webApp.SetTenantResolver(std::make_shared<Tenancy::FixedTenantResolver>(context),
            Tenancy::TenancyMode::Control);
        webApp.SetTenantResourceRegistry(registry);
        ASSERT_EQ(registry->GetAll().size(), 1u);

        crow::request req;
        req.url = "/api/me";
        req.add_header(std::string(Tenancy::kSiteHeaderName), "acme");
        crow::response resp;
        Endpoints::TenantResolutionGuard::context guarded;
        webApp.GetApp().get_middleware<Endpoints::TenantResolutionGuard>()
            .before_handle(req, resp, guarded);
        EXPECT_EQ(resp.code, 421);
        EXPECT_FALSE(guarded.resolved);
        EXPECT_TRUE(registry->GetAll().empty());
    });
}

}  // namespace
