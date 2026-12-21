#include "sql_util/table_helpers/external_login_codes.h"

#include <gtest/gtest.h>

#include "db_schema/external_login_codes.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

constexpr int64_t kMinuteUs = 60LL * 1000000LL;

int64_t NowUs(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
}

ExternalLoginCodeIdentity SampleIdentity() {
    ExternalLoginCodeIdentity identity;
    identity.provider = "google";
    identity.subject = "sub-1";
    identity.email = "person@example.com";
    identity.emailVerified = true;
    identity.firstName = "Pat";
    identity.lastName = "Lee";
    return identity;
}

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

TEST(ExternalLoginCodesTest, AddCodeStoresTheIdentityAndFindLiveReadsIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoginCodesAdd", [&](Transaction& transaction) {
        ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        int64_t id = codes.AddCode(
            transaction, "hash-1", SampleIdentity(), "site-a",
            NowUs(transaction) + 5 * kMinuteUs);
        EXPECT_GT(id, 0);

        KeyValueTable row = codes.FindLive(transaction, "hash-1", "site-a");
        ASSERT_FALSE(row.empty());
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesId), std::to_string(id));
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesProvider), "google");
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesSubject), "sub-1");
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesEmail), "person@example.com");
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesEmailVerified), "t");
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesFirstName), "Pat");
        EXPECT_EQ(Column(row, DbSchema::kExternalLoginCodesLastName), "Lee");
    });
}

TEST(ExternalLoginCodesTest, ACodeWorksOnlyOnTheSiteItWasMadeFor) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoginCodesSite", [&](Transaction& transaction) {
        ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        codes.AddCode(transaction, "hash-site", SampleIdentity(), "site-a",
                      NowUs(transaction) + 5 * kMinuteUs);

        EXPECT_FALSE(codes.FindLive(transaction, "hash-site", "site-a").empty());
        EXPECT_TRUE(codes.FindLive(transaction, "hash-site", "site-b").empty());
    });
}

TEST(ExternalLoginCodesTest, AnExpiredCodeIsNotLive) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoginCodesExpired", [&](Transaction& transaction) {
        ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        int64_t id = codes.AddCode(
            transaction, "hash-old", SampleIdentity(), "site-a",
            NowUs(transaction) - kMinuteUs);

        EXPECT_TRUE(codes.FindLive(transaction, "hash-old", "site-a").empty());
        EXPECT_FALSE(codes.Consume(transaction, id));
    });
}

TEST(ExternalLoginCodesTest, ACodeIsConsumedOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoginCodesOnce", [&](Transaction& transaction) {
        ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        int64_t id = codes.AddCode(
            transaction, "hash-once", SampleIdentity(), "site-a",
            NowUs(transaction) + 5 * kMinuteUs);

        EXPECT_TRUE(codes.Consume(transaction, id));
        EXPECT_FALSE(codes.Consume(transaction, id));
        EXPECT_TRUE(codes.FindLive(transaction, "hash-once", "site-a").empty());
    });
}

TEST(ExternalLoginCodesTest, ANeverSeenHashFindsNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoginCodesUnknown", [&](Transaction& transaction) {
        ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        EXPECT_TRUE(codes.FindLive(transaction, "no-such-hash", "site-a").empty());
    });
}

TEST(ExternalLoginCodesTest, AddCodeClearsCodesThatRanOutADayAgo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LoginCodesSweep", [&](Transaction& transaction) {
        ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        const int64_t now = NowUs(transaction);
        codes.AddCode(transaction, "hash-ancient", SampleIdentity(), "site-a",
                      now - 25LL * 60LL * kMinuteUs);
        codes.AddCode(transaction, "hash-fresh", SampleIdentity(), "site-a",
                      now + 5 * kMinuteUs);

        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM external_login_codes WHERE code_hash = 'hash-ancient'"), "0");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM external_login_codes WHERE code_hash = 'hash-fresh'"), "1");
    });
}

}  // namespace
}  // namespace TableHelpers
