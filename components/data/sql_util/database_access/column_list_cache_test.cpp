#include "sql_util/database_access/column_list_cache.h"

#include <algorithm>

#include <gtest/gtest.h>

#include "sql_util/database_access/database_metadata.h"
#include "test/src/util/counting_transaction.h"
#include "test/src/util/database_test_helper.h"

namespace {

bool HasColumn(const DbMeta::DatabaseColumnInfoArray& columns, std::string_view name) {
    return std::any_of(columns.begin(), columns.end(),
        [&](const DbMeta::DatabaseColumnInfo& column) { return column.columnName == name; });
}

TEST(ColumnListCacheTest, KeepsAndForgetsRowsByTable) {
    ColumnListCache cache;
    EXPECT_FALSE(cache.Find("people").has_value());
    cache.Store("people", KeyValueTableArray{{{"column_name", "id"}}});
    cache.Store("classes", KeyValueTableArray{});
    ASSERT_TRUE(cache.Find("people").has_value());
    EXPECT_EQ(cache.Find("people")->at(0).at("column_name"), "id");
    EXPECT_TRUE(cache.Find("classes").has_value());
    EXPECT_EQ(cache.Size(), 2u);
    cache.Clear();
    EXPECT_FALSE(cache.Find("people").has_value());
    EXPECT_EQ(cache.Size(), 0u);
}

TEST(ColumnListCacheTest, KnowsWhichStatementsMayChangeColumns) {
    EXPECT_TRUE(ColumnListCache::MayChangeColumns("CREATE TABLE t (id int)"));
    EXPECT_TRUE(ColumnListCache::MayChangeColumns("  alter table t add column x int"));
    EXPECT_TRUE(ColumnListCache::MayChangeColumns("\n\tDrop TABLE t"));
    EXPECT_TRUE(ColumnListCache::MayChangeColumns("DO $$ BEGIN END $$"));
    EXPECT_TRUE(ColumnListCache::MayChangeColumns("-- a note\nALTER TABLE t ADD x int"));
    EXPECT_TRUE(ColumnListCache::MayChangeColumns("/* why */ CREATE INDEX i ON t (x)"));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns("SELECT * FROM t"));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns("INSERT INTO t VALUES (1)"));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns("UPDATE t SET x = 'DROP'"));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns("DOUBLE"));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns("CREATED"));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns(""));
    EXPECT_FALSE(ColumnListCache::MayChangeColumns("-- only a comment"));
}

TEST(ColumnListCacheTest, ATransactionReadsATablesColumnsOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ATransactionReadsATablesColumnsOnce", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE column_cache_probe (id bigserial PRIMARY KEY, name text)");
        CountingTransaction counting(transaction);

        DbMeta::DatabaseColumnInfoArray first =
            DbMeta::ListColumns(counting, "column_cache_probe");
        DbMeta::DatabaseColumnInfoArray second =
            DbMeta::ListColumns(counting, "column_cache_probe");
        EXPECT_EQ(counting.GetStatementCount(), 1);
        EXPECT_EQ(first, second);
        EXPECT_TRUE(HasColumn(second, "name"));
        EXPECT_EQ(DbMeta::GetPrimaryKey(counting, "column_cache_probe"), "id");
        EXPECT_EQ(counting.GetStatementCount(), 1);
    });
}

TEST(ColumnListCacheTest, AChangeToATableIsReadFresh) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AChangeToATableIsReadFresh", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE column_cache_probe (id bigserial PRIMARY KEY)");
        EXPECT_FALSE(HasColumn(
            DbMeta::ListColumns(transaction, "column_cache_probe"), "added"));

        transaction.RunSqlStatement("ALTER TABLE column_cache_probe ADD COLUMN added text");
        EXPECT_TRUE(HasColumn(
            DbMeta::ListColumns(transaction, "column_cache_probe"), "added"));

        transaction.RunSqlStatement("DROP TABLE column_cache_probe");
        transaction.RunSqlStatement(
            "CREATE TABLE column_cache_probe (other_id bigserial PRIMARY KEY)");
        DbMeta::DatabaseColumnInfoArray recreated =
            DbMeta::ListColumns(transaction, "column_cache_probe");
        EXPECT_TRUE(HasColumn(recreated, "other_id"));
        EXPECT_FALSE(HasColumn(recreated, "id"));
    });
}

// Each transaction starts with nothing kept.
TEST(ColumnListCacheTest, ANewTransactionStartsEmpty) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ANewTransactionStartsEmpty", [&](Transaction& transaction) {
        ASSERT_NE(transaction.GetColumnListCache(), nullptr);
        EXPECT_EQ(transaction.GetColumnListCache()->Size(), 0u);
        CountingTransaction counting(transaction);
        EXPECT_EQ(counting.GetColumnListCache(), transaction.GetColumnListCache());
    });
}

}  // namespace
