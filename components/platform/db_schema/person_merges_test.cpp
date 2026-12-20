#include "person_merges.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "sql_util/database_access/db_and_table_operations.h"

namespace DbSchema {
namespace {

using ::testing::ElementsAre;

TEST(PersonMergesSchemaTest, AnAccountCanBeMergedAwayOnlyOnce) {
    DatabaseInfo info("knotty_yoga_test");
    MakePersonMergesTable(info);

    const TableUniqueValuesArray& uniques =
        info.GetTableInfo(kPersonMergesTable).GetTableUniqueValues();
    ASSERT_EQ(uniques.size(), 1u);
    EXPECT_THAT(uniques[0].columns, ElementsAre(std::string(kPersonMergesDuplicatePersonId)));
}

// The audit has to survive a person being deleted, and the merge walks every
// foreign key that points at people: a foreign key here would have it move its
// own audit rows.
TEST(PersonMergesSchemaTest, TheTableHasNoForeignKeys) {
    DatabaseInfo info("knotty_yoga_test");
    MakePersonMergesTable(info);

    bool wasIfNotExists = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(false);
    std::string sql = DbOps::GenerateCreateTableSql(info, kPersonMergesTable);
    DbOps::SetIfNotExistsMode(wasIfNotExists);

    EXPECT_EQ(sql.find("REFERENCES"), std::string::npos) << sql;
    EXPECT_NE(sql.find("UNIQUE (duplicate_person_id)"), std::string::npos) << sql;
}

}  // namespace
}  // namespace DbSchema
