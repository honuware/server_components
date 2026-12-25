#include "tenants.h"

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "db_schema/tenants.h"
#include "sql_util/database_common.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TenantRow MakeRow(
    std::string_view siteKey, std::string_view databaseName,
    std::string_view displayName) {
    TenantRow row;
    row.siteKey = std::string(siteKey);
    row.databaseName = std::string(databaseName);
    row.displayName = std::string(displayName);
    return row;
}

bool HasSiteKey(const std::vector<TenantRow>& rows, std::string_view siteKey) {
    for (const TenantRow& row : rows) {
        if (row.siteKey == siteKey) return true;
    }
    return false;
}

TEST(TenantsTest, InsertAndLookupRoundTrip) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.InsertAndLookupRoundTrip",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            Tenants tenants(databaseHelper);

            int64_t id = tenants.Insert(
                transaction, MakeRow("acme", "honuware_acme", "Acme Studio"));
            EXPECT_GT(id, 0);

            std::optional<TenantRow> row =
                tenants.LookupBySiteKey(transaction, "acme");
            ASSERT_TRUE(row.has_value());
            EXPECT_EQ(row->id, id);
            EXPECT_EQ(row->siteKey, "acme");
            EXPECT_EQ(row->databaseName, "honuware_acme");
            EXPECT_EQ(row->displayName, "Acme Studio");
            // Column defaults applied.
            EXPECT_EQ(row->status, std::string(DbSchema::kTenantStatusActive));
            EXPECT_EQ(row->maxConnections, 1);
        });
}

TEST(TenantsTest, LookupUnknownSiteKeyReturnsEmpty) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.LookupUnknownSiteKeyReturnsEmpty",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            Tenants tenants(databaseHelper);
            EXPECT_FALSE(tenants.LookupBySiteKey(transaction, "nope").has_value());
        });
}

TEST(TenantsTest, DuplicateSiteKeyThrows) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.DuplicateSiteKeyThrows",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            Tenants tenants(databaseHelper);
            tenants.Insert(transaction, MakeRow("dup", "honuware_dup1", "One"));
            EXPECT_ANY_THROW(
                tenants.Insert(transaction, MakeRow("dup", "honuware_dup2", "Two")));
        });
}

TEST(TenantsTest, DuplicateDatabaseNameThrows) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.DuplicateDatabaseNameThrows",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            Tenants tenants(databaseHelper);
            tenants.Insert(transaction, MakeRow("one", "honuware_shared", "One"));
            EXPECT_ANY_THROW(
                tenants.Insert(transaction, MakeRow("two", "honuware_shared", "Two")));
        });
}

TEST(TenantsTest, ListActiveFiltersSuspended) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.ListActiveFiltersSuspended",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            Tenants tenants(databaseHelper);
            tenants.Insert(transaction, MakeRow("active-a", "honuware_a", "A"));
            tenants.Insert(transaction, MakeRow("suspended-b", "honuware_b", "B"));
            tenants.SetStatus(
                transaction, "suspended-b", DbSchema::kTenantStatusSuspended);

            std::vector<TenantRow> active = tenants.ListActive(transaction);
            EXPECT_TRUE(HasSiteKey(active, "active-a"));
            EXPECT_FALSE(HasSiteKey(active, "suspended-b"));
        });
}

TEST(TenantsTest, SetStatusTransitions) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.SetStatusTransitions",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            Tenants tenants(databaseHelper);
            tenants.Insert(transaction, MakeRow("t", "honuware_t", "T"));
            ASSERT_TRUE(tenants.LookupBySiteKey(transaction, "t").has_value());
            EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->status,
                      std::string(DbSchema::kTenantStatusActive));

            tenants.SetStatus(transaction, "t", DbSchema::kTenantStatusSuspended);
            EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->status,
                      std::string(DbSchema::kTenantStatusSuspended));
        });
}

TEST(TenantsTest, ASetupRemembersTheStatusASiteHadUntilItEnds) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.Setup", [&](Transaction& transaction) {
        Tenants tenants(testDb.GetDatabaseHelper());
        tenants.Insert(transaction, MakeRow("t", "honuware_t", "T"));
        tenants.Insert(transaction, MakeRow("other", "honuware_other", "Other"));
        tenants.SetStatus(transaction, "t", DbSchema::kTenantStatusSuspended);
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->statusBeforeSetup, "");
        for (int i = 0; i < 2; ++i) {
            tenants.BeginSetup(transaction, "t");
            EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->status, "provisioning");
            EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->statusBeforeSetup, "suspended");
        }
        tenants.FinishSetup(transaction, "t", DbSchema::kTenantStatusSuspended);
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->status, "suspended");
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "t")->statusBeforeSetup, "");
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "other")->status, "active");
    });
}

// A server may be updated before its control database is.
TEST(TenantsTest, ReadsATableWithoutTheStatusBeforeSetup) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.OldTable", [&](Transaction& transaction) {
        Tenants tenants(testDb.GetDatabaseHelper());
        tenants.Insert(transaction, MakeRow("old", "honuware_old", "Old"));
        transaction.RunSqlStatement("ALTER TABLE tenants DROP COLUMN status_before_setup");
        ASSERT_TRUE(tenants.LookupBySiteKey(transaction, "old").has_value());
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "old")->statusBeforeSetup, "");
    });
}

TEST(TenantsTest, ListAllHasEveryStatusAndListActiveOnlyTheActive) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.ListAll", [&](Transaction& transaction) {
        Tenants tenants(testDb.GetDatabaseHelper());
        const size_t before = tenants.ListAll(transaction).size();
        tenants.Insert(transaction, MakeRow("all-a", "honuware_all_a", "A"));
        tenants.Insert(transaction, MakeRow("all-b", "honuware_all_b", "B"));
        tenants.Insert(transaction, MakeRow("all-c", "honuware_all_c", "C"));
        tenants.SetStatus(transaction, "all-a", DbSchema::kTenantStatusSuspended);
        tenants.SetStatus(transaction, "all-b", DbSchema::kTenantStatusProvisioning);

        const std::vector<TenantRow> all = tenants.ListAll(transaction);
        ASSERT_EQ(all.size(), before + 3);
        EXPECT_EQ(all[before].siteKey, "all-a");
        EXPECT_EQ(all[before + 1].siteKey, "all-b");
        EXPECT_EQ(all[before + 1].status, "provisioning");
        EXPECT_EQ(all[before + 2].siteKey, "all-c");

        const std::vector<TenantRow> active = tenants.ListActive(transaction);
        EXPECT_FALSE(HasSiteKey(active, "all-a"));
        EXPECT_FALSE(HasSiteKey(active, "all-b"));
        EXPECT_TRUE(HasSiteKey(active, "all-c"));
    });
}

TEST(TenantsTest, LooksUpBySiteDatabase) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.LookupByDatabase", [&](Transaction& transaction) {
        Tenants tenants(testDb.GetDatabaseHelper());
        tenants.Insert(transaction, MakeRow("by-name", "honuware_by_name", "Named"));
        const auto row = tenants.LookupByDatabaseName(transaction, "honuware_by_name");
        ASSERT_TRUE(row.has_value());
        EXPECT_EQ(row->siteKey, "by-name");
        EXPECT_EQ(tenants.LookupById(transaction, row->id)->databaseName, "honuware_by_name");
        EXPECT_FALSE(tenants.LookupById(transaction, row->id + 1000).has_value());
        EXPECT_FALSE(tenants.LookupByDatabaseName(transaction, "honuware_nobody").has_value());
    });
}

TEST(TenantsTest, SetsTheDisplayNameAndTheConnectionsOfOneSite) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantsTest.SetNameAndConnections", [&](Transaction& transaction) {
        Tenants tenants(testDb.GetDatabaseHelper());
        tenants.Insert(transaction, MakeRow("one", "honuware_set_one", "One"));
        tenants.Insert(transaction, MakeRow("two", "honuware_set_two", "Two"));

        const auto updated = [&] {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT updated_us > 0 FROM tenants WHERE site_key = 'one'") == "t";
        };
        transaction.RunSqlStatement("UPDATE tenants SET updated_us = 0");
        EXPECT_FALSE(updated());
        // A name is text, even one that reads as SQL.
        tenants.SetDisplayName(transaction, "one", "now_us()");
        EXPECT_TRUE(updated());
        tenants.SetMaxConnections(transaction, "one", 4);
        EXPECT_THROW(tenants.SetMaxConnections(transaction, "one", 0), std::invalid_argument);

        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "one")->displayName, "now_us()");
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "one")->maxConnections, 4);
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "two")->displayName, "Two");
        EXPECT_EQ(tenants.LookupBySiteKey(transaction, "two")->maxConnections, 1);
    });
}

}  // namespace
}  // namespace TableHelpers
