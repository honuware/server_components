#pragma once

#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/database_util.h"
#include "sql_util/database_access/transaction.h"
#include "test/src/util/global_database_test_support.h"

// The name of a real database one test makes for itself: gone before the test
// starts (a run that crashed may have left it) and after it ends. It's the test
// program's own database's name with a suffix, so two repos' or two platforms' runs
// on one PostgreSQL never share it. Keep the suffix short, lower case.
//
// Declare it before anything that connects to the database.
class ScratchDatabase {
public:
    explicit ScratchDatabase(std::string_view suffix)
        : name_(GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo().GetDatabaseName() +
              "_" + std::string(suffix)) {
        Drop();
    }
    ~ScratchDatabase() {
        try {
            Drop();
        } catch (const std::exception&) {
            // The next run drops it.
        }
    }
    ScratchDatabase(const ScratchDatabase&) = delete;
    ScratchDatabase& operator=(const ScratchDatabase&) = delete;

    const std::string& Name() const { return name_; }

    void Create() const {
        MakeNoDatabaseHelper().RunInTransaction("ScratchDatabase", [&](Transaction& transaction) {
            DbUtil::MakeDatabase(transaction, name_);
        });
    }

    bool Exists() const {
        bool exists = false;
        MakeNoDatabaseHelper().RunInTransaction("ScratchDatabase", [&](Transaction& transaction) {
            exists = transaction.RunSqlStatementReturningOneValue(
                "SELECT COUNT(*) FROM pg_database WHERE datname = $1", name_) == "1";
        });
        return exists;
    }

private:
    void Drop() const {
        MakeNoDatabaseHelper().RunInTransaction("ScratchDatabase", [&](Transaction& transaction) {
            transaction.RunSqlStatementReturningStringTable(
                "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname = $1",
                name_);
            DbUtil::ClearDatabase(transaction, name_);
        });
    }

    std::string name_;
};
