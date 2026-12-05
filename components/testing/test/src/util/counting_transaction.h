#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "sql_util/database_access/transaction_provider.h"

// Beta feedback 9.1 — measure first. A Transaction that counts every statement
// it runs and forwards each one, unchanged, to the transaction it wraps. A test
// hands it to whatever it measures (an EndpointTestHelper, a helper's method)
// in place of the test's own transaction, so the rows, the rollback and the
// answers are exactly what they would have been; only the count is new.
//
// Every statement the codebase runs goes through one of the five *Helper
// methods below (TransactionImpl is the only other Transaction), so the count
// is the number of round trips to the database.
//
// Thread-safe: endpoints queue work on the thread pool, which re-enters the
// same transaction from a worker thread.
class StatementLog {
public:
    void Record(std::string_view statement);
    int64_t GetCount() const;
    // Every statement recorded since the last Reset, in order. For working out
    // WHICH queries dominate a count, not for asserting exact SQL.
    std::vector<std::string> GetStatements() const;
    void Reset();

private:
    std::atomic<int64_t> count_{0};
    mutable std::mutex mutex_;
    std::vector<std::string> statements_;
};

class CountingTransaction : public Transaction {
public:
    explicit CountingTransaction(Transaction& inner);
    // Records into `log`, which the caller owns and which must outlive this.
    // Several CountingTransactions can share one log.
    CountingTransaction(Transaction& inner, StatementLog& log);
    CountingTransaction(const CountingTransaction&) = delete;
    CountingTransaction& operator=(const CountingTransaction&) = delete;
    ~CountingTransaction() override = default;

    // Statements run through THIS transaction (or its shared log) since
    // construction or the last ResetStatementCount().
    int64_t GetStatementCount() const;
    std::vector<std::string> GetStatements() const;
    void ResetStatementCount();

    DataResults RunSqlStatementReturningDataResultsHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;
    KeyValueTableArray RunSqlStatementReturningKeyValueTableArrayHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;
    StringTable RunSqlStatementReturningStringTableHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;
    KeyValueTable RunSqlStatementReturningOneRowHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;
    std::string RunSqlStatementReturningOneValueHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;
    void RunSqlStatementHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;

    // The wrapped transaction's, so a column list read through this wrapper
    // is kept exactly as it would be without it: the counts are the real ones.
    ColumnListCache* GetColumnListCache() override {
        return inner_.GetColumnListCache();
    }

private:
    Transaction& inner_;
    StatementLog ownLog_;
    StatementLog& log_;
};

// The provider form: wraps another provider, and every transaction it hands
// out counts into the one shared log. For code that is given a provider rather
// than a transaction.
class CountingTransactionProvider : public TransactionProvider {
public:
    explicit CountingTransactionProvider(TransactionProviderPtr inner);
    CountingTransactionProvider(const CountingTransactionProvider&) = delete;
    CountingTransactionProvider& operator=(const CountingTransactionProvider&) = delete;
    ~CountingTransactionProvider() override = default;

    void RunInTransaction(TransactionProvider::DatabaseFunc databaseFunc) override;

    int64_t GetStatementCount() const;
    std::vector<std::string> GetStatements() const;
    void ResetStatementCount();

private:
    TransactionProviderPtr inner_;
    StatementLog log_;
};

using CountingTransactionProviderPtr = std::shared_ptr<CountingTransactionProvider>;

CountingTransactionProviderPtr MakeCountingTransactionProvider(
    TransactionProviderPtr inner);
