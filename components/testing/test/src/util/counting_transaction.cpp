#include "counting_transaction.h"

#include <utility>

void StatementLog::Record(std::string_view statement) {
    count_.fetch_add(1);
    std::lock_guard<std::mutex> lock(mutex_);
    statements_.emplace_back(statement);
}

int64_t StatementLog::GetCount() const {
    return count_.load();
}

std::vector<std::string> StatementLog::GetStatements() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return statements_;
}

void StatementLog::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    count_.store(0);
    statements_.clear();
}

CountingTransaction::CountingTransaction(Transaction& inner)
    : inner_(inner), log_(ownLog_) {
}

CountingTransaction::CountingTransaction(Transaction& inner, StatementLog& log)
    : inner_(inner), log_(log) {
}

int64_t CountingTransaction::GetStatementCount() const {
    return log_.GetCount();
}

std::vector<std::string> CountingTransaction::GetStatements() const {
    return log_.GetStatements();
}

void CountingTransaction::ResetStatementCount() {
    log_.Reset();
}

DataResults CountingTransaction::RunSqlStatementReturningDataResultsHelper(
    std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) {
    log_.Record(sqlStatement);
    return inner_.RunSqlStatementReturningDataResultsHelper(
        sqlStatement, execParamsHelper);
}

KeyValueTableArray CountingTransaction::RunSqlStatementReturningKeyValueTableArrayHelper(
    std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) {
    log_.Record(sqlStatement);
    return inner_.RunSqlStatementReturningKeyValueTableArrayHelper(
        sqlStatement, execParamsHelper);
}

StringTable CountingTransaction::RunSqlStatementReturningStringTableHelper(
    std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) {
    log_.Record(sqlStatement);
    return inner_.RunSqlStatementReturningStringTableHelper(
        sqlStatement, execParamsHelper);
}

KeyValueTable CountingTransaction::RunSqlStatementReturningOneRowHelper(
    std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) {
    log_.Record(sqlStatement);
    return inner_.RunSqlStatementReturningOneRowHelper(
        sqlStatement, execParamsHelper);
}

std::string CountingTransaction::RunSqlStatementReturningOneValueHelper(
    std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) {
    log_.Record(sqlStatement);
    return inner_.RunSqlStatementReturningOneValueHelper(
        sqlStatement, execParamsHelper);
}

void CountingTransaction::RunSqlStatementHelper(
    std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) {
    log_.Record(sqlStatement);
    inner_.RunSqlStatementHelper(sqlStatement, execParamsHelper);
}

CountingTransactionProvider::CountingTransactionProvider(TransactionProviderPtr inner)
    : inner_(std::move(inner)) {
}

void CountingTransactionProvider::RunInTransaction(
    TransactionProvider::DatabaseFunc databaseFunc) {
    inner_->RunInTransaction([&](Transaction& transaction) {
        CountingTransaction counting(transaction, log_);
        databaseFunc(counting);
    });
}

int64_t CountingTransactionProvider::GetStatementCount() const {
    return log_.GetCount();
}

std::vector<std::string> CountingTransactionProvider::GetStatements() const {
    return log_.GetStatements();
}

void CountingTransactionProvider::ResetStatementCount() {
    log_.Reset();
}

CountingTransactionProviderPtr MakeCountingTransactionProvider(
    TransactionProviderPtr inner) {
    return std::make_shared<CountingTransactionProvider>(std::move(inner));
}
