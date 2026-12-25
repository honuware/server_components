#include "request_site.h"

#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include <crow.h>
#include <gtest/gtest.h>

#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/tenant_domains.h"
#include "db_schema/tenants.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"
#include "web_app.h"

namespace Endpoints {
namespace {

using Outcome = RequestSite::Outcome;
using Tenancy::TenancyMode;

crow::request Request(const std::string& site, const std::string& host) {
    crow::request req;
    req.url = "/api/me";
    if (!site.empty()) req.add_header("X-Honuware-Site", site);
    if (!host.empty()) req.add_header("Host", host);
    return req;
}

// "acme" at acme.example (its primary) and www.acme.example, "birch" at
// birch.example, and an address of Birch's that isn't ready.
struct Sites {
    Sites(Transaction& transaction, DatabaseHelper database)
        : transaction(transaction), tenants(database), domains(database),
          resolver(MakeTestTransactionProvider(transaction), database, std::chrono::seconds(30),
              [this] { return now; }),
          registry([](const Tenancy::TenantContext&) {
              return std::make_shared<Tenancy::TenantResources>();
          }) {
        CreateTenantDomainsTable(transaction);
        const int64_t acme = AddSite("acme");
        const int64_t birch = AddSite("birch");
        AddDomain(acme, "acme.example", true, DbSchema::kDomainStatusActive);
        AddDomain(acme, "www.acme.example", false, DbSchema::kDomainStatusActive);
        AddDomain(birch, "birch.example", false, DbSchema::kDomainStatusActive);
        AddDomain(birch, "soon.birch.example", false, DbSchema::kDomainStatusPendingCertificate);
    }
    int64_t AddSite(const std::string& key) {
        TableHelpers::TenantRow row;
        row.siteKey = key;
        row.databaseName = "request_site_" + key;
        row.displayName = key;
        return tenants.Insert(transaction, row);
    }
    void AddDomain(int64_t id, const std::string& domain, bool primary, std::string_view status) {
        TableHelpers::TenantDomainRow row;
        row.tenantId = id;
        row.domain = domain;
        row.isPrimary = primary;
        row.status = std::string(status);
        domains.Insert(transaction, row);
    }
    RequestSite Find(const std::string& site, const std::string& host = "") {
        return FindRequestSite(&resolver, TenancyMode::Control, &registry, Request(site, host));
    }

    Transaction& transaction;
    TableHelpers::Tenants tenants;
    TableHelpers::TenantDomains domains;
    std::chrono::steady_clock::time_point now{std::chrono::hours(1)};
    Tenancy::ControlDbTenantResolver resolver;
    Tenancy::TenantResourceRegistry registry;
};

void WithSites(const std::function<void(Sites&)>& body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RequestSite", [&](Transaction& transaction) {
        Sites sites(transaction, testDb.GetDatabaseHelper());
        body(sites);
    });
}

TEST(TenantRequestSiteTest, ByHostFindsTheSiteWhoseActiveAddressItIs) {
    WithSites([](Sites& sites) {
        for (const char* host : {"acme.example", "ACME.Example", "acme.example:8443"}) {
            const RequestSite site = sites.Find("by-host", host);
            ASSERT_EQ(site.outcome, Outcome::Found) << host;
            EXPECT_EQ(site.tenant.siteKey, "acme");
            EXPECT_TRUE(site.byHost);
            EXPECT_EQ(site.domain, "acme.example");
            EXPECT_EQ(site.primaryDomain, "acme.example");
        }
        EXPECT_EQ(sites.Find("by-host", "www.acme.example").primaryDomain, "acme.example");
        const RequestSite birch = sites.Find("by-host", "birch.example");
        EXPECT_EQ(birch.tenant.siteKey, "birch");
        EXPECT_EQ(birch.primaryDomain, "") << "it has none";
    });
}

TEST(TenantRequestSiteTest, ByHostRefusesAnAddressThatIsNobodysYet) {
    WithSites([](Sites& sites) {
        for (const char* host : {"nobody.example", "soon.birch.example", "", "acme", "by-host",
                 "acme.example, birch.example", "acme.example/x", "[::1]", "acme.example:80:80"}) {
            const RequestSite site = sites.Find("by-host", host);
            EXPECT_EQ(site.outcome, Outcome::Unknown) << host;
            EXPECT_EQ(site.tenant.tenantId, 0) << host;
        }
    });
}

TEST(TenantRequestSiteTest, AnyOtherValueIsASiteKeyWhateverTheHost) {
    WithSites([](Sites& sites) {
        const RequestSite site = sites.Find("birch", "acme.example");
        ASSERT_EQ(site.outcome, Outcome::Found);
        EXPECT_EQ(site.tenant.siteKey, "birch");
        EXPECT_FALSE(site.byHost);
        EXPECT_EQ(sites.Find("", "acme.example").outcome, Outcome::MissingHeader);
        for (const char* key : {"nobody", "acme.example", "BY-HOST", "Acme"}) {
            EXPECT_EQ(sites.Find(key, "acme.example").outcome, Outcome::Unknown) << key;
        }
    });
}

TEST(TenantRequestSiteTest, AKeyThatIsNotUtf8IsUnknownAndTheNextRequestIsServed) {
    WithSites([](Sites& sites) {
        EXPECT_EQ(sites.Find("\xff").outcome, Outcome::Unknown);
        EXPECT_EQ(sites.Find("birch").outcome, Outcome::Found);
    });
}

// A row from before the key was reserved must not catch every client's requests.
TEST(TenantRequestSiteTest, ASiteCalledByHostNeverAnswersForAnAddress) {
    WithSites([](Sites& sites) {
        sites.AddSite("by-host");
        EXPECT_EQ(sites.Find("by-host", "nobody.example").outcome, Outcome::Unknown);
        EXPECT_EQ(sites.Find("by-host", "acme.example").tenant.siteKey, "acme");
    });
}

TEST(TenantRequestSiteTest, ASuspendedSiteIsRefusedOnceTheAnswerRunsOutAndLosesItsResources) {
    WithSites([](Sites& sites) {
        const RequestSite before = sites.Find("by-host", "acme.example");
        sites.registry.GetOrCreate(before.tenant);
        sites.tenants.SetStatus(sites.transaction, "acme", DbSchema::kTenantStatusSuspended);
        EXPECT_EQ(sites.Find("by-host", "acme.example").outcome, Outcome::Found);

        sites.now += std::chrono::seconds(30);
        EXPECT_EQ(sites.Find("by-host", "acme.example").outcome, Outcome::Suspended);
        EXPECT_EQ(sites.Find("acme").outcome, Outcome::Suspended);
        EXPECT_TRUE(sites.registry.GetAll().empty());
        EXPECT_EQ(sites.Find("birch").outcome, Outcome::Found);
    });
}

TEST(TenantRequestSiteTest, AnUnfinishedSiteIsUnknown) {
    WithSites([](Sites& sites) {
        sites.tenants.SetStatus(sites.transaction, "acme", DbSchema::kTenantStatusProvisioning);
        EXPECT_EQ(sites.Find("acme").outcome, Outcome::Unknown);
        EXPECT_EQ(sites.Find("by-host", "acme.example").outcome, Outcome::Unknown);
    });
}

TEST(TenantRequestSiteTest, SaysWhenTheSiteCannotBeLookedUp) {
    class Down : public TransactionProvider {
        void RunInTransaction(DatabaseFunc) override { throw std::runtime_error("refused"); }
    };
    TestDatabaseUtil testDb;
    Tenancy::ControlDbTenantResolver resolver(
        std::make_shared<Down>(), testDb.GetDatabaseHelper());
    for (const char* key : {"acme", "by-host"}) {
        EXPECT_EQ(FindRequestSite(&resolver, TenancyMode::Control, nullptr,
            Request(key, "acme.example")).outcome, Outcome::Unavailable) << key;
    }
}

TEST(TenantRequestSiteTest, AServerWithOneSiteKnowsNothingOfAddresses) {
    Tenancy::TenantContext context;
    context.siteKey = "only";
    Tenancy::FixedTenantResolver resolver(context);
    const auto find = [&](const std::string& key) {
        return FindRequestSite(
            &resolver, TenancyMode::Fixed, nullptr, Request(key, "acme.example"));
    };
    EXPECT_EQ(find("").outcome, Outcome::Found);
    EXPECT_FALSE(find("only").byHost);
    EXPECT_EQ(find("by-host").outcome, Outcome::Unknown);
    EXPECT_EQ(FindRequestSite(nullptr, TenancyMode::Fixed, nullptr, Request("", "")).outcome,
        Outcome::NoTenancy);
}

// The guard found the site when the request arrived; a site changed since then
// doesn't move it, or leave it with none.
TEST(TenantRequestSiteTest, ARequestKeepsTheSiteTheGuardFound) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RequestSiteFor", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& webApp = endpointHelper.GetWebApp();
        endpointHelper.InstallControlModeTenants(transaction, "site-alpha", "site-beta");

        crow::request req = Request("site-alpha", "");
        EXPECT_EQ(RequestSiteFor(webApp, req).tenant.siteKey, "site-alpha")
            << "found afresh where the guard hasn't run";

        WebApp::AppType::context_t middlewareContext{};
        req.middleware_context = &middlewareContext;
        auto& guarded = webApp.GetApp().get_context<TenantResolutionGuard>(req);
        guarded.resolved = true;
        guarded.site.outcome = Outcome::Found;
        guarded.site.tenant.siteKey = "as-it-was";
        EXPECT_EQ(RequestSiteFor(webApp, req).tenant.siteKey, "as-it-was");
    });
}

}  // namespace
}  // namespace Endpoints
