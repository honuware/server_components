#include "business_logic/tenancy/platform_site.h"

#include <memory>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "db_schema/tenants.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"

namespace Tenancy {
namespace {

TEST(PlatformRequestsSiteTest, TheVariableNamesThePlatformsSite) {
    const auto with = [](std::optional<std::string> value) {
        return [value](const std::string& name) -> std::optional<std::string> {
            EXPECT_EQ(name, "HONUWARE_PLATFORM_SITE_KEY");
            return value;
        };
    };
    EXPECT_EQ(ReadPlatformSiteKey(with("platform")), "platform");
    EXPECT_EQ(ReadPlatformSiteKey(with(std::nullopt)), "");

    EXPECT_TRUE(IsPlatformSite("platform", "platform"));
    EXPECT_FALSE(IsPlatformSite("platform", "studio"));
    EXPECT_FALSE(IsPlatformSite("platform", ""));
    EXPECT_TRUE(IsPlatformSite("", "studio")) << "unset, every site is its own";
}

TEST(PlatformRequestsSiteTest, OnlyASiteThisDeploymentServesIsFound) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PlatformSiteFind", [&](Transaction& transaction) {
        TenantContext context;
        context.tenantId = 7;
        context.siteKey = "platform";
        context.status = std::string(DbSchema::kTenantStatusActive);
        bool complete = true;
        const auto makeRegistry = [&] {
            return TenantResourceRegistry([&](const TenantContext& site) {
                auto resources = std::make_shared<TenantResources>();
                resources->context = site;
                resources->databaseHelper = testDb.GetDatabaseHelper();
                if (complete) resources->transactionProvider = MakeTestTransactionProvider(transaction);
                return resources;
            });
        };
        FixedTenantResolver resolver(context);
        TenantResourceRegistry registry = makeRegistry();
        const TenantResourcesPtr found = FindPlatformSite("platform", &resolver, &registry);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(found->context.tenantId, 7);

        EXPECT_EQ(FindPlatformSite("elsewhere", &resolver, &registry), nullptr);
        EXPECT_EQ(FindPlatformSite("", &resolver, &registry), nullptr);
        EXPECT_EQ(FindPlatformSite("platform", nullptr, &registry), nullptr);
        EXPECT_EQ(FindPlatformSite("platform", &resolver, nullptr), nullptr);

        context.status = std::string(DbSchema::kTenantStatusSuspended);
        FixedTenantResolver suspended(context);
        EXPECT_EQ(FindPlatformSite("platform", &suspended, &registry), nullptr);
        context.status = std::string(DbSchema::kTenantStatusProvisioning);
        FixedTenantResolver unfinished(context);
        EXPECT_EQ(FindPlatformSite("platform", &unfinished, &registry), nullptr);

        complete = false;
        TenantResourceRegistry noDatabase = makeRegistry();
        EXPECT_EQ(FindPlatformSite("platform", &resolver, &noDatabase), nullptr);
    });
}

}  // namespace
}  // namespace Tenancy
