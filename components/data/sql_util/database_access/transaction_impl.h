#pragma

#include "transaction.h"
#include "column_list_cache.h"

class TransactionImpl : public Transaction {
public:
    TransactionImpl(pqxx::transaction_base& trans);
    TransactionImpl(const TransactionImpl&) = delete;
    TransactionImpl& operator=(const TransactionImpl&) = delete;
    ~TransactionImpl() = default;

    DataResults RunSqlStatementReturningDataResultsHelper(
        std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) override;

    KeyValueTableArray RunSqlStatementReturningKeyValueTableArrayHelper(
        std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) override;

    StringTable RunSqlStatementReturningStringTableHelper(
        std::string_view sqlStatement, const ExecParamsHelper& execParamsHelper) override;

    KeyValueTable RunSqlStatementReturningOneRowHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;

    std::string RunSqlStatementReturningOneValueHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;

    void RunSqlStatementHelper(
        std::string_view sqlStatement,
        const ExecParamsHelper& execParamsHelper) override;

    ColumnListCache* GetColumnListCache() override;

private:
    // Empties the column cache ahead of a statement that may change columns.
    void BeforeStatement(std::string_view sqlStatement);

    pqxx::transaction_base& trans_;
    ColumnListCache columnListCache_;
};

