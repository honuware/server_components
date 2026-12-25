#include "tenant_domains.h"

#include <functional>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "db_schema/tenant_domains.h"
#include "db_schema/tenants.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "util/types.h"

namespace TableHelpers {
namespace {

struct Control {
    Transaction& transaction;
    TenantDomains domains;
    int64_t acme;
    int64_t birch;
    DatabaseHelper databaseHelper;

    int64_t Add(int64_t tenantId, const std::string& domain,
        std::string_view status = DbSchema::kDomainStatusActive, bool primary = false) {
        TenantDomainRow row;
        row.tenantId = tenantId;
        row.domain = domain;
        row.status = std::string(status);
        row.isPrimary = primary;
        return domains.Insert(transaction, row);
    }
    TenantDomainRow Find(const std::string& domain) {
        return domains.LookupByDomain(transaction, domain).value();
    }
};

void WithTwoSites(const std::function<void(Control&)>& body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantDomainsTest", [&](Transaction& transaction) {
        CreateTenantDomainsTable(transaction);
        Tenants tenants(testDb.GetDatabaseHelper());
        const auto addSite = [&](const std::string& key) {
            TenantRow row;
            row.siteKey = key;
            row.databaseName = "domains_" + key;
            row.displayName = key;
            return tenants.Insert(transaction, row);
        };
        const int64_t acme = addSite("acme");
        const int64_t birch = addSite("birch");
        Control control{transaction, TenantDomains(testDb.GetDatabaseHelper()), acme, birch,
            testDb.GetDatabaseHelper()};
        body(control);
    });
}

TEST(TenantDomainsTest, InsertsWithTheColumnsDefaultsAndLooksUp) {
    WithTwoSites([](Control& control) {
        TenantDomainRow row;
        row.tenantId = control.acme;
        row.domain = "acme.example";
        const int64_t id = control.domains.Insert(control.transaction, row);

        const TenantDomainRow found = control.Find("acme.example");
        EXPECT_EQ(found.id, id);
        EXPECT_EQ(found.tenantId, control.acme);
        EXPECT_FALSE(found.isPrimary);
        EXPECT_EQ(found.dnsMode, "external");
        EXPECT_EQ(found.status, "pending_dns");
        EXPECT_EQ(found.statusDetail, "");
        EXPECT_FALSE(
            control.domains.LookupByDomain(control.transaction, "nobody.example").has_value());
    });
}

TEST(TenantDomainsTest, KeepsWhatItIsGivenAndSaysWhenARowChanged) {
    WithTwoSites([](Control& control) {
        TenantDomainRow row;
        row.tenantId = control.acme;
        row.domain = "acme.example";
        row.dnsMode = std::string(DbSchema::kDnsModeRoute53);
        row.status = std::string(DbSchema::kDomainStatusActive);
        row.statusDetail = "checked";
        const int64_t id = control.domains.Insert(control.transaction, row);
        EXPECT_EQ(control.Find("acme.example").dnsMode, "route53");
        EXPECT_EQ(control.Find("acme.example").statusDetail, "checked");

        const auto changes = [&](const std::function<void()>& change) {
            control.transaction.RunSqlStatement("UPDATE tenant_domains SET updated_us = 0");
            change();
            return control.transaction.RunSqlStatementReturningOneValue(
                "SELECT updated_us > 0 FROM tenant_domains WHERE domain = 'acme.example'") == "t";
        };
        EXPECT_TRUE(changes([&] {
            control.domains.SetStatus(control.transaction, id, DbSchema::kDomainStatusActive);
        }));
        EXPECT_TRUE(changes([&] { control.domains.SetPrimary(control.transaction, id); }));
        EXPECT_FALSE(changes([&] { control.domains.SetPrimary(control.transaction, id); }))
            << "it's the primary already";
    });
}

TEST(TenantDomainsTest, RefusesADomainThatIsNotWrittenAsStored) {
    WithTwoSites([](Control& control) {
        for (const char* domain : {"", "Acme.example", "https://acme.example", "acme.example:80",
                 "acme.example/", "acme.example."}) {
            EXPECT_THROW(control.Add(control.acme, domain), std::invalid_argument) << domain;
        }
        EXPECT_TRUE(control.domains.ListByTenant(control.transaction, control.acme).empty());
    });
}

TEST(TenantDomainsTest, ADomainBelongsToOneSite) {
    WithTwoSites([](Control& control) {
        control.Add(control.acme, "acme.example");
        EXPECT_ANY_THROW(control.Add(control.birch, "acme.example"));
    });
}

TEST(TenantDomainsTest, ListsOneSitesDomainsInOrder) {
    WithTwoSites([](Control& control) {
        control.Add(control.acme, "www.acme.example");
        control.Add(control.birch, "birch.example");
        control.Add(control.acme, "acme.example", DbSchema::kDomainStatusFailed);
        const auto rows = control.domains.ListByTenant(control.transaction, control.acme);
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(rows[0].domain, "www.acme.example");
        EXPECT_EQ(rows[1].domain, "acme.example");
    });
}

TEST(TenantDomainsTest, SetsAStatusWithItsDetail) {
    WithTwoSites([](Control& control) {
        const int64_t id = control.Add(control.acme, "acme.example");
        control.domains.SetStatus(control.transaction, id, DbSchema::kDomainStatusFailed, "now_us()");
        EXPECT_EQ(control.Find("acme.example").status, "failed");
        EXPECT_EQ(control.Find("acme.example").statusDetail, "now_us()");
        control.domains.SetStatus(control.transaction, id, DbSchema::kDomainStatusActive);
        EXPECT_EQ(control.Find("acme.example").statusDetail, "");
        EXPECT_THROW(control.domains.SetStatus(
            control.transaction, id + 1000, DbSchema::kDomainStatusActive), std::runtime_error);
        EXPECT_ANY_THROW(control.domains.SetStatus(control.transaction, id, "ready"))
            << "the check constraint";
    });
}

TEST(TenantDomainsTest, SettingAPrimaryClearsTheOldOneOfThatSiteOnly) {
    WithTwoSites([](Control& control) {
        control.Add(control.acme, "old.example", DbSchema::kDomainStatusActive, /*primary=*/true);
        control.Add(control.birch, "birch.example", DbSchema::kDomainStatusActive, true);
        const int64_t next = control.Add(control.acme, "new.example");

        control.domains.SetPrimary(control.transaction, next);
        control.domains.SetPrimary(control.transaction, next);  // again changes nothing

        EXPECT_FALSE(control.Find("old.example").isPrimary);
        EXPECT_TRUE(control.Find("new.example").isPrimary);
        EXPECT_TRUE(control.Find("birch.example").isPrimary);
        EXPECT_EQ(control.domains.ActivePrimary(control.transaction, control.acme)->domain,
            "new.example");
    });
}

TEST(TenantDomainsTest, OnlyAnActiveDomainCanBeThePrimary) {
    WithTwoSites([](Control& control) {
        control.Add(control.acme, "old.example", DbSchema::kDomainStatusActive, true);
        const int64_t waiting =
            control.Add(control.acme, "new.example", DbSchema::kDomainStatusPendingCertificate);
        EXPECT_THROW(
            control.domains.SetPrimary(control.transaction, waiting), std::runtime_error);
        EXPECT_THROW(
            control.domains.SetPrimary(control.transaction, waiting + 1000), std::runtime_error);
        EXPECT_THROW(control.Add(control.birch, "birch.example",
            DbSchema::kDomainStatusPendingDns, true), std::invalid_argument);
        EXPECT_TRUE(control.Find("old.example").isPrimary);
    });
}

TEST(TenantDomainsTest, APrimaryThatIsNoLongerActiveIsNotTheActivePrimary) {
    WithTwoSites([](Control& control) {
        EXPECT_FALSE(
            control.domains.ActivePrimary(control.transaction, control.acme).has_value());
        const int64_t id =
            control.Add(control.acme, "acme.example", DbSchema::kDomainStatusActive, true);
        control.domains.SetStatus(control.transaction, id, DbSchema::kDomainStatusFailed);
        EXPECT_FALSE(
            control.domains.ActivePrimary(control.transaction, control.acme).has_value());
    });
}

TEST(TenantDomainsTest, DeletesADomainButNeverThePrimary) {
    WithTwoSites([](Control& control) {
        const int64_t primary =
            control.Add(control.acme, "acme.example", DbSchema::kDomainStatusActive, true);
        const int64_t extra = control.Add(control.acme, "www.acme.example");
        EXPECT_THROW(control.domains.Delete(control.transaction, primary), std::runtime_error);
        control.domains.Delete(control.transaction, extra);
        control.domains.Delete(control.transaction, extra);  // already gone
        const auto left = control.domains.ListByTenant(control.transaction, control.acme);
        ASSERT_EQ(left.size(), 1u);
        EXPECT_EQ(left[0].domain, "acme.example");
    });
}

TEST(TenantDomainsTest, DropsEveryDomainOfAnUnfinishedSiteAndOfNoOther) {
    WithTwoSites([](Control& control) {
        Tenants tenants(control.databaseHelper);
        tenants.SetStatus(control.transaction, "acme", DbSchema::kTenantStatusProvisioning);
        control.Add(control.acme, "acme.example", DbSchema::kDomainStatusActive, true);
        control.Add(control.birch, "birch.example", DbSchema::kDomainStatusActive, true);
        control.domains.DeleteForProvisioningTenant(control.transaction, control.acme);
        control.domains.DeleteForProvisioningTenant(control.transaction, control.birch);
        tenants.DeleteProvisioning(control.transaction, control.acme);
        tenants.DeleteProvisioning(control.transaction, control.birch);

        EXPECT_FALSE(tenants.LookupBySiteKey(control.transaction, "acme").has_value());
        EXPECT_TRUE(tenants.LookupBySiteKey(control.transaction, "birch").has_value());
        EXPECT_FALSE(
            control.domains.LookupByDomain(control.transaction, "acme.example").has_value());
        EXPECT_TRUE(control.Find("birch.example").isPrimary);
    });
}

// The database's own rule, for whatever writes the table some other way.
TEST(TenantDomainsTest, TheDatabaseAllowsOnePrimaryPerSite) {
    WithTwoSites([](Control& control) {
        control.Add(control.acme, "acme.example", DbSchema::kDomainStatusActive, true);
        control.Add(control.acme, "www.acme.example");
        EXPECT_ANY_THROW(control.transaction.RunSqlStatement(
            "UPDATE tenant_domains SET is_primary = TRUE WHERE domain = 'www.acme.example'"));
    });
}

}  // namespace
}  // namespace TableHelpers
