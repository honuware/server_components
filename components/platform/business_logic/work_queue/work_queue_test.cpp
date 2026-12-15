#include "business_logic/work_queue/work_queue.h"

#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "db_schema/work_items.h"
#include "test/src/util/database_test_helper.h"
#include "util/types.h"

// H14 (CommunityFinder EV6, its OQ10): the work queue's rules, each case from
// EV6 §1.5's test list plus the input checks.
namespace Work {
namespace {

constexpr int64_t kFiveMinutesUs = 5LL * 60LL * 1000000LL;
constexpr std::string_view kKind = "feed_import";

// Moves an item's deadline into the past, as if its run had hung. (Only the
// database clock counts, so a test can't simply wait five minutes.)
void ExpireItem(Transaction& transaction, int64_t id) {
    transaction.RunSqlStatement(
        "UPDATE work_items SET deadline_us = now_us() - 1 WHERE id = $1", StringFromInt(id));
}

TEST(WorkQueueTest, StartThenFinishRemovesTheItem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueStartFinish", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());

        std::optional<WorkItem> item =
            queue.Start(transaction, kKind, "42", R"({"url":"https://example.com/a.ics"})", kFiveMinutesUs);
        ASSERT_TRUE(item.has_value());
        EXPECT_GT(item->id, 0);
        EXPECT_EQ(item->kind, kKind);
        EXPECT_EQ(item->itemKey, "42");
        EXPECT_EQ(item->payload, R"({"url":"https://example.com/a.ics"})");
        EXPECT_EQ(item->sequenceId, 1);
        EXPECT_EQ(item->status, DbSchema::kWorkItemsStatusRunning);
        // created_us and the deadline read the clock separately, so allow the
        // few microseconds between them.
        EXPECT_NEAR(static_cast<double>(item->deadlineUs - item->createdUs),
                    static_cast<double>(kFiveMinutesUs), 1000000.0);
        ASSERT_EQ(queue.List(transaction, kKind).size(), 1u);

        EXPECT_TRUE(queue.Finish(transaction, item->id, item->sequenceId));
        EXPECT_TRUE(queue.List(transaction, kKind).empty());
        // A second finish of the same run finds nothing.
        EXPECT_FALSE(queue.Finish(transaction, item->id, item->sequenceId));
    });
}

TEST(WorkQueueTest, ASecondStartOnALiveKeyReturnsNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueSecondStart", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());
        std::optional<WorkItem> first = queue.Start(transaction, kKind, "42", "first", kFiveMinutesUs);
        ASSERT_TRUE(first.has_value());

        EXPECT_FALSE(queue.Start(transaction, kKind, "42", "second", kFiveMinutesUs).has_value());

        // The first run's item is untouched, and still finishes.
        std::vector<WorkItem> items = queue.List(transaction, kKind);
        ASSERT_EQ(items.size(), 1u);
        EXPECT_EQ(items[0].payload, "first");
        EXPECT_EQ(items[0].sequenceId, 1);
        EXPECT_TRUE(queue.Finish(transaction, first->id, first->sequenceId));

        // Once it has finished, the key is free again.
        EXPECT_TRUE(queue.Start(transaction, kKind, "42", "third", kFiveMinutesUs).has_value());
    });
}

TEST(WorkQueueTest, AStartPastTheDeadlineTakesOverAndTheOldRunCannotFinish) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueTakeOver", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());
        std::optional<WorkItem> hung = queue.Start(transaction, kKind, "42", "hung run", kFiveMinutesUs);
        ASSERT_TRUE(hung.has_value());
        ExpireItem(transaction, hung->id);

        std::optional<WorkItem> next = queue.Start(transaction, kKind, "42", "next run", kFiveMinutesUs);
        ASSERT_TRUE(next.has_value());
        EXPECT_EQ(next->id, hung->id);  // the same row, taken over
        EXPECT_EQ(next->sequenceId, hung->sequenceId + 1);
        EXPECT_EQ(next->payload, "next run");
        EXPECT_EQ(next->status, DbSchema::kWorkItemsStatusRunning);
        const int64_t now = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        EXPECT_GT(next->deadlineUs, now);  // a fresh deadline

        // The hung run comes back and tries to finish: refused.
        EXPECT_FALSE(queue.Finish(transaction, hung->id, hung->sequenceId));
        ASSERT_EQ(queue.List(transaction, kKind).size(), 1u);
        // The run that took over finishes normally.
        EXPECT_TRUE(queue.Finish(transaction, next->id, next->sequenceId));
    });
}

TEST(WorkQueueTest, ACancelledItemCannotFinishAndIsTakenOver) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueCancel", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());
        std::optional<WorkItem> item = queue.Start(transaction, kKind, "42", "{}", kFiveMinutesUs);
        ASSERT_TRUE(item.has_value());

        EXPECT_TRUE(queue.Cancel(transaction, item->id));
        EXPECT_EQ(queue.List(transaction, kKind).at(0).status, DbSchema::kWorkItemsStatusCancelled);
        EXPECT_FALSE(queue.Finish(transaction, item->id, item->sequenceId));
        // Cancel on an item that isn't there.
        EXPECT_FALSE(queue.Cancel(transaction, item->id + 1000));

        // A cancelled item doesn't hold its key until the deadline: the next
        // Start (a curator's "Import now", say) takes it over at once.
        std::optional<WorkItem> next = queue.Start(transaction, kKind, "42", "{}", kFiveMinutesUs);
        ASSERT_TRUE(next.has_value());
        EXPECT_EQ(next->sequenceId, item->sequenceId + 1);
        EXPECT_EQ(next->status, DbSchema::kWorkItemsStatusRunning);
    });
}

TEST(WorkQueueTest, AFinishPastTheDeadlineFails) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueLateFinish", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());
        std::optional<WorkItem> item = queue.Start(transaction, kKind, "42", "{}", kFiveMinutesUs);
        ASSERT_TRUE(item.has_value());
        ExpireItem(transaction, item->id);

        EXPECT_FALSE(queue.Finish(transaction, item->id, item->sequenceId));
        // Left for the cleanup (or the next Start) to deal with.
        EXPECT_EQ(queue.List(transaction, kKind).size(), 1u);
    });
}

TEST(WorkQueueTest, DeleteExpiredKeepsLiveItems) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueDeleteExpired", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());
        std::optional<WorkItem> live = queue.Start(transaction, kKind, "live", "{}", kFiveMinutesUs);
        std::optional<WorkItem> cancelled = queue.Start(transaction, kKind, "cancelled", "{}", kFiveMinutesUs);
        std::optional<WorkItem> expired = queue.Start(transaction, kKind, "expired", "{}", kFiveMinutesUs);
        ASSERT_TRUE(live && cancelled && expired);
        queue.Cancel(transaction, cancelled->id);
        ExpireItem(transaction, expired->id);

        const int64_t now = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        EXPECT_EQ(queue.DeleteExpired(transaction, now), 1);

        // Live items stay, cancelled ones included until their own deadline.
        std::vector<WorkItem> left = queue.List(transaction, kKind);
        ASSERT_EQ(left.size(), 2u);
        for (const WorkItem& item : left) {
            EXPECT_NE(item.itemKey, "expired");
        }
        EXPECT_TRUE(queue.Finish(transaction, live->id, live->sequenceId));
    });
}

TEST(WorkQueueTest, StartRefusesAnEmptyKindOrKeyOrATimeoutThatIsNotPositive) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkQueueBadInput", [&](Transaction& transaction) {
        WorkQueue queue(testDb.GetDatabaseHelper());
        EXPECT_THROW(queue.Start(transaction, "", "42", "{}", kFiveMinutesUs), std::invalid_argument);
        EXPECT_THROW(queue.Start(transaction, kKind, "", "{}", kFiveMinutesUs), std::invalid_argument);
        EXPECT_THROW(queue.Start(transaction, kKind, "42", "{}", 0), std::invalid_argument);
        EXPECT_THROW(queue.Start(transaction, kKind, "42", "{}", -1), std::invalid_argument);
        EXPECT_TRUE(queue.List(transaction, kKind).empty());
    });
}

}  // namespace
}  // namespace Work
