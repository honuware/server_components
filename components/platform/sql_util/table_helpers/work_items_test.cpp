#include "sql_util/table_helpers/work_items.h"

#include <string>

#include <gtest/gtest.h>

#include "db_schema/work_items.h"
#include "sql_util/database_common.h"
#include "test/src/util/database_test_helper.h"
#include "util/types.h"

// H14: the single statements WorkQueue runs. The queue's rules (takeover,
// cancel, deadlines) are tested through WorkQueue in work_queue_test.cpp; these
// pin what each statement returns and the table's constraints.
namespace TableHelpers {
namespace {

constexpr int64_t kFiveMinutesUs = 5LL * 60LL * 1000000LL;

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

TEST(WorkItemsTest, StartOrTakeOverAddsARunningItem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsAdds", [&](Transaction& transaction) {
        WorkItems workItems(testDb.GetDatabaseHelper());
        const int64_t before = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));

        KeyValueTable row = workItems.StartOrTakeOver(
            transaction, "feed_import", "42", R"({"url":"https://example.com/a.ics"})", kFiveMinutesUs);

        ASSERT_FALSE(row.empty());
        EXPECT_EQ(Column(row, DbSchema::kWorkItemsKind), "feed_import");
        EXPECT_EQ(Column(row, DbSchema::kWorkItemsItemKey), "42");
        EXPECT_EQ(Column(row, DbSchema::kWorkItemsPayload), R"({"url":"https://example.com/a.ics"})");
        EXPECT_EQ(Column(row, DbSchema::kWorkItemsSequenceId), "1");
        EXPECT_EQ(Column(row, DbSchema::kWorkItemsStatus), DbSchema::kWorkItemsStatusRunning);
        EXPECT_GE(std::stoll(Column(row, DbSchema::kWorkItemsDeadlineUs)), before + kFiveMinutesUs);

        // GetWorkItem reads back the same row.
        const int64_t id = std::stoll(Column(row, DbSchema::kWorkItemsId));
        EXPECT_EQ(Column(workItems.GetWorkItem(transaction, id), DbSchema::kWorkItemsItemKey), "42");
    });
}

TEST(WorkItemsTest, StartOrTakeOverReturnsNothingForALiveKey) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsLiveKey", [&](Transaction& transaction) {
        WorkItems workItems(testDb.GetDatabaseHelper());
        ASSERT_FALSE(workItems.StartOrTakeOver(transaction, "feed_import", "7", "{}", kFiveMinutesUs).empty());
        EXPECT_TRUE(workItems.StartOrTakeOver(transaction, "feed_import", "7", "{}", kFiveMinutesUs).empty());
        // The same key under another kind is a different item.
        EXPECT_FALSE(workItems.StartOrTakeOver(transaction, "page_scan", "7", "{}", kFiveMinutesUs).empty());
    });
}

TEST(WorkItemsTest, DeleteIfCurrentDeletesOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsDeleteOnce", [&](Transaction& transaction) {
        WorkItems workItems(testDb.GetDatabaseHelper());
        KeyValueTable row = workItems.StartOrTakeOver(transaction, "feed_import", "1", "{}", kFiveMinutesUs);
        const int64_t id = std::stoll(Column(row, DbSchema::kWorkItemsId));

        EXPECT_FALSE(workItems.DeleteIfCurrent(transaction, id, 2));  // wrong sequence id
        EXPECT_TRUE(workItems.DeleteIfCurrent(transaction, id, 1));
        EXPECT_FALSE(workItems.DeleteIfCurrent(transaction, id, 1));
        EXPECT_TRUE(workItems.GetWorkItem(transaction, id).empty());
    });
}

TEST(WorkItemsTest, SetCancelledNeedsAnItem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsSetCancelled", [&](Transaction& transaction) {
        WorkItems workItems(testDb.GetDatabaseHelper());
        KeyValueTable row = workItems.StartOrTakeOver(transaction, "feed_import", "1", "{}", kFiveMinutesUs);
        const int64_t id = std::stoll(Column(row, DbSchema::kWorkItemsId));

        EXPECT_TRUE(workItems.SetCancelled(transaction, id));
        EXPECT_EQ(Column(workItems.GetWorkItem(transaction, id), DbSchema::kWorkItemsStatus),
                  DbSchema::kWorkItemsStatusCancelled);
        EXPECT_FALSE(workItems.SetCancelled(transaction, id + 1000));
    });
}

TEST(WorkItemsTest, GetWorkItemsByKindIsOneKindOldestFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsByKind", [&](Transaction& transaction) {
        WorkItems workItems(testDb.GetDatabaseHelper());
        workItems.StartOrTakeOver(transaction, "feed_import", "first", "{}", kFiveMinutesUs);
        workItems.StartOrTakeOver(transaction, "page_scan", "other", "{}", kFiveMinutesUs);
        workItems.StartOrTakeOver(transaction, "feed_import", "second", "{}", kFiveMinutesUs);

        KeyValueTableArray rows = workItems.GetWorkItemsByKind(transaction, "feed_import");
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(Column(rows[0], DbSchema::kWorkItemsItemKey), "first");
        EXPECT_EQ(Column(rows[1], DbSchema::kWorkItemsItemKey), "second");
        EXPECT_TRUE(workItems.GetWorkItemsByKind(transaction, "nothing").empty());
    });
}

TEST(WorkItemsTest, DeleteExpiredCountsWhatItDeletes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsDeleteExpired", [&](Transaction& transaction) {
        WorkItems workItems(testDb.GetDatabaseHelper());
        KeyValueTable live = workItems.StartOrTakeOver(transaction, "feed_import", "live", "{}", kFiveMinutesUs);
        KeyValueTable stale = workItems.StartOrTakeOver(transaction, "feed_import", "stale", "{}", kFiveMinutesUs);
        const int64_t staleDeadline = std::stoll(Column(stale, DbSchema::kWorkItemsDeadlineUs));

        // Just after the stale item's deadline: only it is past.
        transaction.RunSqlStatement(
            "UPDATE work_items SET deadline_us = $1 WHERE item_key = 'stale'",
            StringFromInt(staleDeadline - kFiveMinutesUs));
        EXPECT_EQ(workItems.DeleteExpired(transaction, staleDeadline - kFiveMinutesUs + 1), 1);
        EXPECT_EQ(workItems.GetWorkItemsByKind(transaction, "feed_import").size(), 1u);
        EXPECT_EQ(workItems.DeleteExpired(transaction, staleDeadline - kFiveMinutesUs + 1), 0);
    });
}

// The status CHECK rejects anything but running and cancelled. A constraint
// violation aborts the transaction, so this is the test's last statement.
TEST(WorkItemsTest, StatusMustBeRunningOrCancelled) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsStatusCheck", [&](Transaction& transaction) {
        EXPECT_THROW(
            transaction.RunSqlStatement(
                "INSERT INTO work_items (kind, item_key, payload, sequence_id, status, deadline_us) "
                "VALUES ('feed_import', '1', '{}', 1, 'done', 0)"),
            std::exception);
    });
}

}  // namespace
}  // namespace TableHelpers
