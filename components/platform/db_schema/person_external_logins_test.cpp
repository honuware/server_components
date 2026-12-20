#include "person_external_logins.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "people.h"
#include "sql_util/database_access/db_and_table_operations.h"

namespace DbSchema {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

std::string CreateTableSql() {
    DatabaseInfo info("honuware_test");
    MakePeopleTable(info);
    MakePersonExternalLoginsTable(info);

    bool wasIfNotExists = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(false);
    std::string sql = DbOps::GenerateCreateTableSql(info, kPersonExternalLoginsTable);
    DbOps::SetIfNotExistsMode(wasIfNotExists);
    return sql;
}

TEST(PersonExternalLoginsSchemaTest, AProvidersAccountLinksToOnePerson) {
    DatabaseInfo info("honuware_test");
    MakePeopleTable(info);
    MakePersonExternalLoginsTable(info);

    const TableUniqueValuesArray& uniques =
        info.GetTableInfo(kPersonExternalLoginsTable).GetTableUniqueValues();
    ASSERT_EQ(uniques.size(), 1u);
    EXPECT_THAT(uniques[0].columns,
        ElementsAre(std::string(kPersonExternalLoginsProvider),
                    std::string(kPersonExternalLoginsSubject)));
}

TEST(PersonExternalLoginsSchemaTest, HasEveryColumnThePlanNames) {
    const std::string sql = CreateTableSql();
    for (std::string_view column : {
             kPersonExternalLoginsId,
             kPersonExternalLoginsPersonId,
             kPersonExternalLoginsProvider,
             kPersonExternalLoginsSubject,
             kPersonExternalLoginsEmail,
             kPersonExternalLoginsLinkedUs,
             kPersonExternalLoginsLastUsedUs }) {
        EXPECT_THAT(sql, HasSubstr(std::string(column))) << column;
    }
}

TEST(PersonExternalLoginsSchemaTest, PersonIdReferencesPeople) {
    EXPECT_THAT(CreateTableSql(), HasSubstr("REFERENCES people"));
}

}  // namespace
}  // namespace DbSchema
