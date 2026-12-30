#include "assistant_tables.h"

#include <set>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "people.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "test/src/util/database_test_helper.h"

namespace DbSchema {
namespace {

using ::testing::HasSubstr;

DatabaseInfo MakeInfo() {
    DatabaseInfo info("honuware_test");
    MakePeopleTable(info);
    MakeAssistantTables(info);
    return info;
}

std::string CreateTableSql(std::string_view table) {
    const bool wasIfNotExists = DbOps::IsIfNotExistsMode();
    DbOps::SetIfNotExistsMode(false);
    std::string sql = DbOps::GenerateCreateTableSql(MakeInfo(), table);
    DbOps::SetIfNotExistsMode(wasIfNotExists);
    return sql;
}

// The migration goes by AssistantTables(), so a table registered but left off it
// would never reach a database that already exists.
TEST(AssistantTablesTest, TheListNamesEveryTableThatIsRegistered) {
    std::set<std::string> registered;
    for (const std::string& table : MakeInfo().GetAllTables()) {
        registered.insert(table);
    }
    registered.erase(std::string(kPeopleTable));

    std::set<std::string> listed;
    for (std::string_view table : AssistantTables()) {
        listed.insert(std::string(table));
    }
    EXPECT_EQ(listed, registered);
    EXPECT_EQ(listed.size(), 11u);
}

TEST(AssistantTablesTest, EveryTableThatNamesAPersonGoesWithThem) {
    for (std::string_view table : {
             kAssistantConversationsTable, kAssistantActionsTable,
             kAssistantPersonUsageDailyTable, kAssistantNoticeAcknowledgementsTable }) {
        EXPECT_THAT(CreateTableSql(table), HasSubstr("REFERENCES people(id) ON DELETE CASCADE")) << table;
    }
    EXPECT_THAT(CreateTableSql(kAssistantConversationsTable),
                HasSubstr("REFERENCES assistant_visitors(id) ON DELETE CASCADE"));
    for (std::string_view table : {
             kAssistantMessagesTable, kAssistantActionsTable, kAssistantConversationTroublesTable }) {
        EXPECT_THAT(CreateTableSql(table),
                    HasSubstr("REFERENCES assistant_conversations(id) ON DELETE CASCADE")) << table;
    }
}

// A JSON column would rewrite the text (spaces, key order), and Claude refuses
// a thinking block that comes back changed.
TEST(AssistantTablesTest, StoredJsonIsKeptAsText) {
    for (std::string_view table : {
             kAssistantPromptSnapshotsTable, kAssistantMessagesTable, kAssistantActionsTable }) {
        const std::string sql = CreateTableSql(table);
        EXPECT_THAT(sql, ::testing::Not(HasSubstr(" JSON"))) << sql;
    }
}

TEST(AssistantTablesTest, AStatusRoleTierOrThumbNobodyDefinedIsRefused) {
    EXPECT_THAT(CreateTableSql(kAssistantConversationsTable),
                HasSubstr("CHECK (status IN ('open', 'ended', 'capped'))"));
    EXPECT_THAT(CreateTableSql(kAssistantConversationsTable),
                HasSubstr("CHECK (tier IN ('visitor', 'member', 'staff', 'admin'))"));
    EXPECT_THAT(CreateTableSql(kAssistantMessagesTable),
                HasSubstr("CHECK (role IN ('user', 'assistant', 'system'))"));
    EXPECT_THAT(CreateTableSql(kAssistantMessagesTable),
                HasSubstr("CHECK (feedback IN ('up', 'down'))"));
    EXPECT_THAT(CreateTableSql(kAssistantActionsTable),
                HasSubstr("CHECK (status IN ('pending', 'confirmed', 'cancelled', 'expired', 'done', 'failed'))"));
    EXPECT_THAT(CreateTableSql(kAssistantConversationTroublesTable),
                HasSubstr("CHECK (trouble IN ('no_words', 'lost_tools', 'out_of_steps', 'out_of_time', "
                          "'too_long', 'asked_again'))"));
    EXPECT_THAT(CreateTableSql(kAssistantVisitorUsageDailyTable),
                HasSubstr("CHECK (counted_by IN ('browser', 'address'))"));
    EXPECT_THAT(CreateTableSql(kAssistantConversationsTable),
                HasSubstr("CHECK ((person_id IS NULL) <> (visitor_id IS NULL))"));
}

// The statements a new database is built with, run in the order it uses.
TEST(AssistantTablesTest, TheTablesAreCreatedFromScratch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantTablesFromScratch", [&](Transaction& transaction) {
        for (std::string_view table : AssistantTables()) {
            DbOps::DropTable(transaction, table);
        }
        const DatabaseInfo info = MakeInfo();
        for (std::string_view table : AssistantTables()) {
            DbOps::DropIfExistsAndCreateTable(transaction, info, table);
        }
        CreateAssistantIndexes(transaction);
        for (std::string_view table : AssistantTables()) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                          "SELECT count(*) FROM " + std::string(table)), "0") << table;
        }
    });
}

TEST(AssistantTablesTest, TheIndexesCanBeCreatedTwice) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantIndexes", [&](Transaction& transaction) {
        CreateAssistantIndexes(transaction);
        EXPECT_NO_THROW(CreateAssistantIndexes(transaction));
        CreateAssistantVisitorIndexes(transaction);
        EXPECT_NO_THROW(CreateAssistantVisitorIndexes(transaction));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM pg_indexes WHERE indexname LIKE 'assistant\\_%\\_idx'"),
                  "5");
    });
}

// What is kept of a visitor leads to nobody.
TEST(AssistantTablesTest, AVisitorsRowsNameNoPerson) {
    for (std::string_view table : { kAssistantVisitorsTable, kAssistantVisitorUsageDailyTable }) {
        EXPECT_THAT(CreateTableSql(table), ::testing::Not(HasSubstr("people"))) << table;
    }
}

}  // namespace
}  // namespace DbSchema
