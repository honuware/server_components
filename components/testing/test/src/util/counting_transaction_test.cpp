#include "counting_transaction.h"

#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"

// Beta feedback 9.1 — the counter every query-ceiling test reads, so it is
// checked itself: each statement kind counts once, the answer comes back
// untouched, and the rows land in the wrapped transaction.

TEST(CountingTransactionTest, CountsEveryKindOfStatementOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CountsEveryKindOfStatementOnce", [&](Transaction& transaction) {
        CountingTransaction counting(transaction);
        EXPECT_EQ(counting.GetStatementCount(), 0);

        counting.RunSqlStatement("CREATE TEMP TABLE counting_probe (value int)");
        counting.RunSqlStatement("INSERT INTO counting_probe VALUES (7)");
        EXPECT_EQ(counting.RunSqlStatementReturningOneValue(
            "SELECT value FROM counting_probe"), "7");
        EXPECT_EQ(counting.RunSqlStatementReturningOneRow(
            "SELECT value FROM counting_probe")["value"], "7");
        EXPECT_EQ(counting.RunSqlStatementReturningKeyValueTableArray(
            "SELECT value FROM counting_probe").size(), 1u);
        EXPECT_EQ(counting.RunSqlStatementReturningStringTable(
            "SELECT value FROM counting_probe").size(), 1u);
        EXPECT_EQ(counting.RunSqlStatementReturningDataResults(
            "SELECT value FROM counting_probe").dataTable.size(), 1u);

        EXPECT_EQ(counting.GetStatementCount(), 7);
    });
}

TEST(CountingTransactionTest, ForwardsParametersAndWritesToTheWrappedTransaction) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ForwardsParameters", [&](Transaction& transaction) {
        CountingTransaction counting(transaction);
        counting.RunSqlStatement("CREATE TEMP TABLE counting_probe (value text)");
        counting.RunSqlStatement("INSERT INTO counting_probe VALUES ($1)", "seen");

        // Read back WITHOUT the counter: the row is in the real transaction.
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT value FROM counting_probe"), "seen");
        EXPECT_EQ(counting.GetStatementCount(), 2);
    });
}

TEST(CountingTransactionTest, RecordsTheStatementsInOrderAndResets) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RecordsTheStatements", [&](Transaction& transaction) {
        CountingTransaction counting(transaction);
        counting.RunSqlStatementReturningOneValue("SELECT 1");
        counting.RunSqlStatementReturningOneValue("SELECT 2");
        EXPECT_EQ(counting.GetStatements(),
                  (std::vector<std::string>{ "SELECT 1", "SELECT 2" }));

        counting.ResetStatementCount();
        EXPECT_EQ(counting.GetStatementCount(), 0);
        EXPECT_TRUE(counting.GetStatements().empty());
        counting.RunSqlStatementReturningOneValue("SELECT 3");
        EXPECT_EQ(counting.GetStatementCount(), 1);
    });
}

TEST(CountingTransactionTest, TwoTransactionsCanShareOneLog) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TwoTransactionsShareOneLog", [&](Transaction& transaction) {
        StatementLog log;
        CountingTransaction first(transaction, log);
        CountingTransaction second(transaction, log);
        first.RunSqlStatementReturningOneValue("SELECT 1");
        second.RunSqlStatementReturningOneValue("SELECT 2");
        EXPECT_EQ(log.GetCount(), 2);
        EXPECT_EQ(first.GetStatementCount(), 2);
    });
}

TEST(CountingTransactionTest, TheProviderCountsEveryTransactionItHandsOut) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TheProviderCounts", [&](Transaction& transaction) {
        CountingTransactionProviderPtr provider =
            MakeCountingTransactionProvider(MakeTestTransactionProvider(transaction));
        std::string answer;
        provider->RunInTransaction([&](Transaction& counted) {
            answer = counted.RunSqlStatementReturningOneValue("SELECT 'a'");
        });
        provider->RunInTransaction([&](Transaction& counted) {
            counted.RunSqlStatementReturningOneValue("SELECT 'b'");
            counted.RunSqlStatementReturningOneValue("SELECT 'c'");
        });
        EXPECT_EQ(answer, "a");
        EXPECT_EQ(provider->GetStatementCount(), 3);

        provider->ResetStatementCount();
        EXPECT_EQ(provider->GetStatementCount(), 0);
    });
}
