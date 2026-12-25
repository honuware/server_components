#pragma once

#include <stdexcept>
#include <utility>

#include "sql_util/database_access/transaction_provider.h"

// One connection of a test: each RunInTransaction is a savepoint of the test's own
// transaction, so one that throws is undone by itself and SET TRANSACTION READ ONLY
// ends with it, as when each really is a transaction. Opening a second inside the
// first throws: on a site's one connection it would wait for itself for ever.
class ApartTransactionProvider : public TransactionProvider {
public:
    explicit ApartTransactionProvider(Transaction& transaction) : transaction_(transaction) {}
    ApartTransactionProvider(const ApartTransactionProvider&) = delete;
    ApartTransactionProvider& operator=(const ApartTransactionProvider&) = delete;

    void RunInTransaction(DatabaseFunc databaseFunc) override {
        if (open_) throw std::logic_error("a second transaction on the one connection");
        open_ = true;
        transaction_.RunSqlStatement("SAVEPOINT apart");
        try {
            databaseFunc(transaction_);
            transaction_.RunSqlStatement("RELEASE SAVEPOINT apart");
        } catch (...) {
            open_ = false;
            transaction_.RunSqlStatement("ROLLBACK TO SAVEPOINT apart");
            throw;
        }
        open_ = false;
    }

private:
    Transaction& transaction_;
    bool open_ = false;
};
