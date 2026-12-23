#include "platform_requests.h"

#include <string>

#include <gtest/gtest.h>

#include "sql_util/database_access/db_and_table_operations.h"

namespace DbSchema {
namespace {

// Its people and studios are in other databases: a foreign key could only point
// at the wrong ones.
TEST(PlatformRequestsSchemaTest, HasNoForeignKeysAndKnowsItsKindsAndStatuses) {
	DatabaseInfo info("platform_requests_test");
	MakePlatformRequestsTable(info);
	const bool wasIfNotExists = DbOps::IsIfNotExistsMode();
	DbOps::SetIfNotExistsMode(false);
	const std::string sql = DbOps::GenerateCreateTableSql(info, kPlatformRequestsTable);
	DbOps::SetIfNotExistsMode(wasIfNotExists);

	EXPECT_EQ(sql.find("REFERENCES"), std::string::npos) << sql;
	EXPECT_NE(sql.find("kind IN ('question', 'feature_request')"), std::string::npos) << sql;
	EXPECT_NE(sql.find("sender_role IN ('staff', 'admin')"), std::string::npos) << sql;
	EXPECT_NE(
		sql.find("status IN ('new', 'answered', 'approved', 'declined', 'filed', 'shipped')"),
		std::string::npos) << sql;
}

}  // namespace
}  // namespace DbSchema
