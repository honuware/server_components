#include "sql_util/table_helpers/support_access.h"

#include <string>

#include <gtest/gtest.h>

#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(SupportAccessTest, KeepsASignInFromItsLinkToItsEnd) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SupportAccess", [&](Transaction& transaction) {
        CreateConsoleTables(transaction);
        SupportSignInRow row;
        row.tenantId = std::stoll(transaction.RunSqlStatementReturningOneValue(
            "INSERT INTO tenants (site_key, database_name, display_name) "
            "VALUES ('sat', 'sat', 'S') RETURNING id"));
        row.operatorPersonId = 5;
        row.operatorName = "Olive";
        row.reason = "A refund";
        SupportAccess access;
        const int64_t now =
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        const int64_t expires = access.AddSignIn(transaction, "token-hash", row, 60'000'000);
        EXPECT_GE(expires, now + 60'000'000);
        EXPECT_FALSE(access.LookupForUpdate(transaction, "other"));
        const auto found = access.LookupForUpdate(transaction, "token-hash");
        ASSERT_TRUE(found);
        EXPECT_EQ(found->tenantId, row.tenantId);
        EXPECT_EQ(found->operatorName, "Olive");
        EXPECT_EQ(found->reason, "A refund");
        EXPECT_EQ(found->expiresUs, expires);
        EXPECT_FALSE(found->usedUs);

        access.MarkUsed(transaction, found->id, "session-hash");
        EXPECT_TRUE(access.LookupForUpdate(transaction, "token-hash")->usedUs);
        ASSERT_TRUE(access.LookupBySession(transaction, row.tenantId, "session-hash"));
        EXPECT_FALSE(access.LookupBySession(transaction, row.tenantId + 1, "session-hash"));
        EXPECT_FALSE(access.LookupBySession(transaction, row.tenantId, ""));

        EXPECT_TRUE(access.ListVisits(transaction, row.tenantId).empty());
        access.AddStarted(transaction, *found, now + 3'600'000'000);
        auto visits = access.ListVisits(transaction, row.tenantId);
        ASSERT_EQ(visits.size(), 1u);
        EXPECT_FALSE(visits[0].signedOut);
        EXPECT_EQ(visits[0].endedUs, now + 3'600'000'000);
        access.AddEnded(transaction, *found);
        access.AddEnded(transaction, *found);
        visits = access.ListVisits(transaction, row.tenantId);
        ASSERT_EQ(visits.size(), 1u);
        EXPECT_TRUE(visits[0].signedOut);
        EXPECT_EQ(visits[0].reason, "A refund");
    });
}

TEST(SupportAccessTest, TheRecordIsOnlyEverAddedTo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SupportEvents", [&](Transaction& transaction) {
        CreateConsoleTables(transaction);
        const auto addSite = [&](const std::string& key) {
            return std::stoll(transaction.RunSqlStatementReturningOneValue(
                "INSERT INTO tenants (site_key, database_name, display_name) "
                "VALUES ($1, $1, 'S') RETURNING id", key));
        };
        SupportSignInRow row;
        row.tenantId = addSite("visited");
        row.operatorPersonId = 5;
        row.operatorName = "Olive";
        row.reason = "A refund";
        SupportAccess access;
        access.AddSignIn(transaction, "token-hash", row, 60'000'000);
        access.AddStarted(
            transaction, access.LookupForUpdate(transaction, "token-hash").value(), 1);
        // A site nobody visited can go, as one whose setup failed does.
        transaction.RunSqlStatement(
            "DELETE FROM tenants WHERE id = $1::bigint", std::to_string(addSite("unvisited")));

        for (const char* sql : {"UPDATE support_events SET reason = ''",
                 "DELETE FROM support_events", "TRUNCATE support_events",
                 "DELETE FROM support_sign_ins", "DELETE FROM tenants WHERE site_key = 'visited'"}) {
            transaction.RunSqlStatement("SAVEPOINT change");
            EXPECT_ANY_THROW(transaction.RunSqlStatement(sql)) << sql;
            transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT change");
        }
        EXPECT_EQ(access.ListVisits(transaction, row.tenantId).size(), 1u);
    });
}

}  // namespace
}  // namespace TableHelpers
