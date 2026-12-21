#include "external_login_codes.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "sql_util/database_access/db_and_table_operations.h"

namespace DbSchema {
namespace {

using ::testing::HasSubstr;

std::string CreateTableSql() {
    DatabaseInfo info("honuware_test");
    MakeExternalLoginCodesTable(info);

    bool wasIfNotExists = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(false);
    std::string sql = DbOps::GenerateCreateTableSql(info, kExternalLoginCodesTable);
    DbOps::SetIfNotExistsMode(wasIfNotExists);
    return sql;
}

TEST(ExternalLoginCodesSchemaTest, HasEveryColumnThePlanNames) {
    const std::string sql = CreateTableSql();
    for (std::string_view column : {
             kExternalLoginCodesId,
             kExternalLoginCodesCodeHash,
             kExternalLoginCodesProvider,
             kExternalLoginCodesSubject,
             kExternalLoginCodesEmail,
             kExternalLoginCodesEmailVerified,
             kExternalLoginCodesSiteKey,
             kExternalLoginCodesExpiresUs,
             kExternalLoginCodesUsedUs,
             kExternalLoginCodesCreatedUs }) {
        EXPECT_THAT(sql, HasSubstr(std::string(column))) << column;
    }
}

TEST(ExternalLoginCodesSchemaTest, TwoCodesCanNotShareAHash) {
    EXPECT_THAT(CreateTableSql(), HasSubstr("code_hash"));
    EXPECT_THAT(CreateTableSql(), HasSubstr("UNIQUE"));
}

}  // namespace
}  // namespace DbSchema
