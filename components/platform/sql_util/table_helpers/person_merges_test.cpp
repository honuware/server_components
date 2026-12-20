#include "sql_util/table_helpers/person_merges.h"

#include <string>

#include <gtest/gtest.h>

#include "db_schema/person_merges.h"
#include "sql_util/database_common.h"
#include "test/src/util/database_test_helper.h"

// VAMP parity Phase 12: the audit table's statements. The merge's rules are
// tested through PersonMergeHelper in person_merge_helper_test.cpp.
namespace TableHelpers {
namespace {

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

TEST(PersonMergesTest, AddMergeStoresWhatWasMergedAndWhoAskedFor) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesAdd", [&](Transaction& transaction) {
        PersonMerges merges(testDb.GetDatabaseHelper());
        const int64_t before = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));

        int64_t id = merges.AddMerge(
            transaction, 7, 9, "dupe@example.com", "Dee", "Dupe", 3, R"({"sessions":{"deleted":2}})");

        EXPECT_GT(id, 0);
        KeyValueTable row = merges.GetMergeOfDuplicate(transaction, 9);
        ASSERT_FALSE(row.empty());
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesId), std::to_string(id));
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesKeptPersonId), "7");
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesDuplicatePersonId), "9");
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesDuplicateEmail), "dupe@example.com");
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesDuplicateFirstName), "Dee");
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesDuplicateLastName), "Dupe");
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesMergedByPersonId), "3");
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesCountsJson), R"({"sessions":{"deleted":2}})");
        EXPECT_GE(std::stoll(Column(row, DbSchema::kPersonMergesMergedAt)), before);
        });
}

TEST(PersonMergesTest, AddMergeWithNobodyAskingLeavesTheMergerEmpty) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesNoMerger", [&](Transaction& transaction) {
        PersonMerges merges(testDb.GetDatabaseHelper());

        merges.AddMerge(transaction, 7, 9, "dupe@example.com", "Dee", "Dupe", std::nullopt, "{}");

        KeyValueTable row = merges.GetMergeOfDuplicate(transaction, 9);
        ASSERT_FALSE(row.empty());
        EXPECT_EQ(Column(row, DbSchema::kPersonMergesMergedByPersonId), "");
        });
}

TEST(PersonMergesTest, APersonIsMergedAwayOnlyOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesOnce", [&](Transaction& transaction) {
        PersonMerges merges(testDb.GetDatabaseHelper());
        merges.AddMerge(transaction, 7, 9, "dupe@example.com", "Dee", "Dupe", std::nullopt, "{}");

        EXPECT_ANY_THROW(
            merges.AddMerge(transaction, 8, 9, "dupe@example.com", "Dee", "Dupe", std::nullopt, "{}"));
        });
}

TEST(PersonMergesTest, GetMergeOfDuplicateIsEmptyForAPersonNeverMerged) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesNone", [&](Transaction& transaction) {
        PersonMerges merges(testDb.GetDatabaseHelper());
        merges.AddMerge(transaction, 7, 9, "dupe@example.com", "Dee", "Dupe", std::nullopt, "{}");

        // The kept account is not a duplicate.
        EXPECT_TRUE(merges.GetMergeOfDuplicate(transaction, 7).empty());
        EXPECT_TRUE(merges.GetMergeOfDuplicate(transaction, 12345).empty());
        });
}

TEST(PersonMergesTest, GetMergesIntoKeptListsEachMergeOldestFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesIntoKept", [&](Transaction& transaction) {
        PersonMerges merges(testDb.GetDatabaseHelper());
        merges.AddMerge(transaction, 7, 9, "a@example.com", "A", "A", std::nullopt, "{}");
        merges.AddMerge(transaction, 7, 10, "b@example.com", "B", "B", std::nullopt, "{}");
        merges.AddMerge(transaction, 8, 11, "c@example.com", "C", "C", std::nullopt, "{}");

        KeyValueTableArray rows = merges.GetMergesIntoKept(transaction, 7);

        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(Column(rows[0], DbSchema::kPersonMergesDuplicatePersonId), "9");
        EXPECT_EQ(Column(rows[1], DbSchema::kPersonMergesDuplicatePersonId), "10");
        EXPECT_TRUE(merges.GetMergesIntoKept(transaction, 99).empty());
        });
}

}  // namespace
}  // namespace TableHelpers
