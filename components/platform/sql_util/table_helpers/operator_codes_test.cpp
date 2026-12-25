#include "sql_util/table_helpers/operator_codes.h"

#include <gtest/gtest.h>

#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(OperatorCodesTest, AKeyIsReplacedUntilItsConfirmed) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OperatorCodes", [&](Transaction& transaction) {
        CreateConsoleTables(transaction);
        OperatorCodes codes;
        EXPECT_FALSE(codes.Lookup(transaction, 7));
        EXPECT_TRUE(codes.SetUnconfirmedSecret(transaction, 7, "first"));
        EXPECT_TRUE(codes.SetUnconfirmedSecret(transaction, 7, "second"));
        auto row = codes.LookupForUpdate(transaction, 7);
        ASSERT_TRUE(row);
        EXPECT_EQ(row->secret, "second");
        EXPECT_FALSE(row->confirmedUs);
        EXPECT_TRUE(row->recoveryCodeHashes.empty());

        row->confirmedUs = 11;
        row->lastUsedStep = 12;
        row->recoveryCodeHashes = {"aa", "bb"};
        row->failedChecks = 3;
        row->lockedUntilUs = 14;
        codes.Save(transaction, *row);
        const auto saved = codes.Lookup(transaction, 7);
        ASSERT_TRUE(saved);
        EXPECT_EQ(saved->confirmedUs, 11);
        EXPECT_EQ(saved->lastUsedStep, 12);
        EXPECT_EQ(saved->recoveryCodeHashes, (std::vector<std::string>{"aa", "bb"}));
        EXPECT_EQ(saved->failedChecks, 3);
        EXPECT_EQ(saved->lockedUntilUs, 14);

        EXPECT_FALSE(codes.SetUnconfirmedSecret(transaction, 7, "third"));
        EXPECT_EQ(codes.Lookup(transaction, 7)->secret, "second");
    });
}

TEST(OperatorCodesTest, ASessionIsOpenUntilItsTimeForItsPersonAndDeletingClosesIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OperatorSessions", [&](Transaction& transaction) {
        CreateConsoleTables(transaction);
        OperatorCodes codes;
        const int64_t now =
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        codes.SetUnconfirmedSecret(transaction, 7, "s");
        codes.OpenSession(transaction, "past", 7, now + 1'000'000);
        EXPECT_FALSE(codes.SessionOpenUntil(transaction, "past", 7)) << "not confirmed yet";
        auto row = codes.Lookup(transaction, 7);
        row->confirmedUs = now;
        codes.Save(transaction, *row);
        EXPECT_TRUE(codes.SessionOpenUntil(transaction, "past", 7));
        codes.OpenSession(transaction, "past", 7, now - 1);
        EXPECT_FALSE(codes.SessionOpenUntil(transaction, "past", 7));
        codes.OpenSession(transaction, "open", 7, now + 60'000'000);
        codes.OpenSession(transaction, "open", 7, now + 90'000'000);
        EXPECT_EQ(codes.SessionOpenUntil(transaction, "open", 7), now + 90'000'000);
        EXPECT_FALSE(codes.SessionOpenUntil(transaction, "open", 8));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM operator_sessions"), "1") << "the one that ran out has gone";

        EXPECT_TRUE(codes.Delete(transaction, 7));
        EXPECT_FALSE(codes.Delete(transaction, 7));
        EXPECT_FALSE(codes.SessionOpenUntil(transaction, "open", 7));
    });
}

}  // namespace
}  // namespace TableHelpers
