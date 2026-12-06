#include "device_tokens.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "people.h"
#include "sql_util/database_access/db_and_table_operations.h"

namespace DbSchema {
namespace {

using ::testing::ElementsAre;

TEST(DeviceTokensSchemaTest, MakeDeviceTokensTableRegistersUuidUniqueConstraint) {
    DatabaseInfo info("knotty_yoga_test");
    MakePeopleTable(info);
    MakeDeviceTokensTable(info);

    const TableUniqueValuesArray& uniques =
        info.GetTableInfo(kDeviceTokensTable).GetTableUniqueValues();
    ASSERT_EQ(uniques.size(), 1u);
    EXPECT_THAT(uniques[0].columns, ElementsAre(std::string(kDeviceTokensUuid)));
}

TEST(DeviceTokensSchemaTest, GenerateCreateTableSqlIncludesUuidUnique) {
    DatabaseInfo info("knotty_yoga_test");
    MakePeopleTable(info);
    MakeDeviceTokensTable(info);

    bool wasIfNotExists = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(false);
    std::string sql = DbOps::GenerateCreateTableSql(info, kDeviceTokensTable);
    DbOps::SetIfNotExistsMode(wasIfNotExists);

    EXPECT_NE(sql.find("UNIQUE (uuid)"), std::string::npos)
        << "expected UNIQUE (uuid) in DDL, got: " << sql;
}

// Beta feedback 11.3 — the rotated-away token's hash and its grace deadline,
// both empty until the first rotation.
TEST(DeviceTokensSchemaTest, GenerateCreateTableSqlIncludesTheGraceColumns) {
    DatabaseInfo info("knotty_yoga_test");
    MakePeopleTable(info);
    MakeDeviceTokensTable(info);

    bool wasIfNotExists = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(false);
    std::string sql = DbOps::GenerateCreateTableSql(info, kDeviceTokensTable);
    DbOps::SetIfNotExistsMode(wasIfNotExists);

    EXPECT_NE(sql.find("previous_secret_hash VARCHAR"), std::string::npos) << sql;
    EXPECT_NE(sql.find("previous_valid_until BIGINT"), std::string::npos) << sql;
    EXPECT_EQ(sql.find("previous_secret_hash VARCHAR NOT NULL"), std::string::npos) << sql;
}

}  // namespace
}  // namespace DbSchema
