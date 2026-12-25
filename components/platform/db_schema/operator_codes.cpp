#include "operator_codes.h"

namespace DbSchema {

void MakeOperatorCodesTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kOperatorCodesTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kOperatorCodesId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnUnique(table, kOperatorCodesPersonId, DB_TYPE_BIGINT);
    databaseInfo.AddColumnSimple(table, kOperatorCodesSecret, DB_TYPE_STRING);
    databaseInfo.AddColumnNullable(table, kOperatorCodesConfirmedUs, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kOperatorCodesLastUsedStep, DB_TYPE_BIGINT, kDatabaseInfoDefaultZero);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kOperatorCodesRecoveryCodeHashes, DB_TYPE_STRING, "''");
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kOperatorCodesFailedChecks, DB_TYPE_BIGINT, kDatabaseInfoDefaultZero);
    databaseInfo.AddColumnNullable(table, kOperatorCodesLockedUntilUs, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kOperatorCodesCreatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
}

void MakeOperatorSessionsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kOperatorSessionsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kOperatorSessionsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnUnique(table, kOperatorSessionsSessionHash, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kOperatorSessionsPersonId, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kOperatorSessionsOpenedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddColumnSimple(table, kOperatorSessionsExpiresUs, DB_TYPE_BIGINT);
}

}  // namespace DbSchema
