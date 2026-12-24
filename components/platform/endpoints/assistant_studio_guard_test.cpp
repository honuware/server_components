#include "endpoints/assistant_studio_guard.h"

#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/tenancy/tenant_header.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/tenants.h"
#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/endpoint_test_helper.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;

class Sites : public Tenancy::TenantResolver {
public:
    std::optional<Tenancy::TenantContext> Resolve(std::string_view siteKey) override {
        for (const Tenancy::TenantContext& site : sites) {
            if (site.siteKey == siteKey) return site;
        }
        return std::nullopt;
    }
    std::optional<std::vector<Tenancy::TenantContext>> ListActive() override {
        return canList ? std::optional(sites) : std::nullopt;
    }
    void Invalidate(std::string_view) override {}
    void InvalidateAll() override {}

    std::vector<Tenancy::TenantContext> sites;
    bool canList = true;
};

// Studios "one", "two" and "three", each with secrets of its own.
struct Deployment {
    Deployment(Transaction& transaction, TestDatabaseUtil& testDb)
        : helper(transaction, testDb), sites(std::make_shared<Sites>()) {
        for (const char* key : {"one", "two", "three"}) {
            Tenancy::TenantContext context;
            context.tenantId = static_cast<int64_t>(sites->sites.size()) + 1;
            context.siteKey = key;
            context.status = std::string(DbSchema::kTenantStatusActive);
            sites->sites.push_back(context);
            secrets[key] = Secrets::Test::MakeTestSecretsHelper();
        }
        const auto connection = MakeTestTransactionProvider(transaction);
        helper.GetWebApp().SetTenantResourceRegistry(std::make_shared<Tenancy::TenantResourceRegistry>(
            [this, connection, database = testDb.GetDatabaseHelper()](
                const Tenancy::TenantContext& context) {
                auto resources = std::make_shared<Tenancy::TenantResources>();
                resources->context = context;
                resources->databaseHelper = database;
                resources->transactionProvider = connection;
                resources->secretsHelper = secrets.at(context.siteKey);
                resources->mailHelper = helper.GetMailHelper();
                return resources;
            }));
        helper.GetWebApp().SetTenantResolver(sites, Tenancy::TenancyMode::Control);
    }

    void Set(const std::string& site, std::string_view key, std::string_view value) {
        if (secrets.at(site)) secrets.at(site)->AddSecretTest(key, value);
    }
    // What `site` is told when it asks to switch its helpdesk on.
    std::string Problem(const std::string& site) {
        crow::request request;
        request.method = crow::HTTPMethod::Put;
        request.add_header(std::string(Tenancy::kSiteHeaderName), site);
        crow::response response;
        EndpointAuthHelper auth(helper.GetWebApp(), request, response);
        auth.Initialize();
        return SecondStudioProblem(auth);
    }

    EndpointTestHelper helper;
    std::shared_ptr<Sites> sites;
    std::map<std::string, Secrets::Test::SecretsHelperTestPtr> secrets;
};

void WithDeployment(const char* name, const std::function<void(Deployment&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Deployment deployment(transaction, testDb);
        test(deployment);
    });
}

TEST(AssistantStudioGuardTest, TheFirstStudioNeedsNoProfile) {
    WithDeployment("StudioGuardFirst", [](Deployment& sites) {
        EXPECT_THAT(sites.Problem("one"), IsEmpty());
        // Its own being on already isn't another studio's.
        sites.Set("one", Secrets::kAssistantEnabledForMembers, "true");
        EXPECT_THAT(sites.Problem("one"), IsEmpty());
    });
}

TEST(AssistantStudioGuardTest, ASecondIsRefusedWhileEitherHasNoProfile) {
    for (std::string_view group : {Secrets::kAssistantEnabledForMembers, Secrets::kAssistantEnabledForStaff,
             Secrets::kAssistantEnabledForAdmins}) {
        WithDeployment("StudioGuardSecond", [&](Deployment& sites) {
            sites.Set("one", group, "true");
            EXPECT_THAT(sites.Problem("two"), HasSubstr("The platform team has to finish")) << group;
            sites.Set("two", Secrets::kAssistantUserProfileId, "uprof_two");
            EXPECT_THAT(sites.Problem("two"), HasSubstr("The platform team has to finish"));
            sites.Set("two", Secrets::kAssistantUserProfileId, "");
            sites.Set("one", Secrets::kAssistantUserProfileId, "uprof_one");
            EXPECT_THAT(sites.Problem("two"), HasSubstr("The platform team has to finish"));
            sites.Set("two", Secrets::kAssistantUserProfileId, "uprof_two");
            EXPECT_THAT(sites.Problem("two"), IsEmpty());

            // A third needs one too, whichever of the others is on.
            EXPECT_THAT(sites.Problem("three"), HasSubstr("The platform team has to finish"));
        });
    }
}

TEST(AssistantStudioGuardTest, ItRefusesWhenItCantSeeTheOtherStudios) {
    WithDeployment("StudioGuardBlind", [](Deployment& sites) {
        sites.sites->canList = false;
        EXPECT_THAT(sites.Problem("one"), HasSubstr("can't be turned on right now"));
        sites.sites->canList = true;
        sites.secrets["two"] = nullptr;
        EXPECT_THAT(sites.Problem("one"), HasSubstr("can't be turned on right now"));
    });
}

TEST(AssistantStudioGuardTest, AServerForOneSiteHasNoOther) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StudioGuardAlone", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        crow::request request;
        crow::response response;
        EndpointAuthHelper auth(helper.GetWebApp(), request, response);
        auth.Initialize();
        EXPECT_THAT(SecondStudioProblem(auth), IsEmpty());
    });
}

}  // namespace
}  // namespace Endpoints
