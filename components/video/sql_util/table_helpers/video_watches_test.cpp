#include "sql_util/table_helpers/video_watches.h"

#include <string>

#include <gtest/gtest.h>

#include "business_logic/person_merge/person_merge_helper.h"
#include "business_logic/person_merge/person_merge_rules.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using VideoTest::AddPerson;
using VideoTest::AddVideo;

TEST(VideoWatchesTableTest, ProgressMovesAndFinishedStays) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoWatchesProgress", [&](Transaction& transaction) {
        VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t person = AddPerson(transaction, testDb, "watches-progress@example.com");
        const int64_t video = AddVideo(transaction, testDb, person, "Watched");
        EXPECT_TRUE(watches.GetWatch(transaction, person, video).empty());

        watches.SaveProgress(transaction, person, video, 5000, false);
        KeyValueTable row = watches.GetWatch(transaction, person, video);
        EXPECT_EQ(row.at("position_ms"), "5000");
        EXPECT_EQ(row.at("finished_at"), "");
        EXPECT_NE(row.at("last_watched_at"), "");

        watches.SaveProgress(transaction, person, video, 95000, true);
        const std::string finishedAt = watches.GetWatch(transaction, person, video).at("finished_at");
        EXPECT_NE(finishedAt, "");

        // Watching it again from the start moves the position, and it's still finished.
        watches.SaveProgress(transaction, person, video, 1000, false);
        row = watches.GetWatch(transaction, person, video);
        EXPECT_EQ(row.at("position_ms"), "1000");
        EXPECT_EQ(row.at("finished_at"), finishedAt);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_watches"), "1");
    });
}

TEST(VideoWatchesTableTest, MarkingWatchedCanBeUndone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoWatchesMark", [&](Transaction& transaction) {
        VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t person = AddPerson(transaction, testDb, "watches-mark@example.com");
        const int64_t video = AddVideo(transaction, testDb, person, "Marked");

        // Never started: marking makes the row.
        watches.SetFinished(transaction, person, video, true);
        EXPECT_NE(watches.GetWatch(transaction, person, video).at("finished_at"), "");
        EXPECT_EQ(watches.GetWatch(transaction, person, video).at("position_ms"), "0");

        watches.SaveProgress(transaction, person, video, 3000, false);
        watches.SetFinished(transaction, person, video, false);
        const KeyValueTable row = watches.GetWatch(transaction, person, video);
        EXPECT_EQ(row.at("finished_at"), "");
        EXPECT_EQ(row.at("position_ms"), "3000");
    });
}

TEST(VideoWatchesTableTest, AListIsOnePersonsOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoWatchesList", [&](Transaction& transaction) {
        VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t person = AddPerson(transaction, testDb, "watches-list@example.com");
        const int64_t other = AddPerson(transaction, testDb, "watches-other@example.com");
        const int64_t first = AddVideo(transaction, testDb, person, "First");
        const int64_t second = AddVideo(transaction, testDb, person, "Second");
        watches.SaveProgress(transaction, person, first, 100, false);
        watches.SaveProgress(transaction, other, first, 200, false);
        watches.SaveProgress(transaction, other, second, 300, false);

        const KeyValueTableArray rows = watches.ListForVideos(transaction, person, { first, second });
        ASSERT_EQ(rows.size(), 1u);
        EXPECT_EQ(rows[0].at("position_ms"), "100");
        EXPECT_TRUE(watches.ListForVideos(transaction, person, {}).empty());
    });
}

TEST(VideoWatchesTableTest, MergingTwoAccountsLeavesOneRowForAVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoWatchesMerge", [&](Transaction& transaction) {
        VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "watches-owner@example.com");
        const int64_t kept = AddPerson(transaction, testDb, "watches-kept@example.com");
        const int64_t duplicate = AddPerson(transaction, testDb, "watches-duplicate@example.com");
        const int64_t both = AddVideo(transaction, testDb, owner, "Both");
        const int64_t onlyDuplicate = AddVideo(transaction, testDb, owner, "Only the duplicate");
        watches.SaveProgress(transaction, kept, both, 1000, false);
        watches.SaveProgress(transaction, duplicate, both, 9000, true);
        watches.SaveProgress(transaction, duplicate, onlyDuplicate, 4000, false);

        PersonMerge::PersonMergeHelper merger(
            testDb.GetDatabaseHelper(), PersonMerge::PersonMergeRules::Framework());
        ASSERT_TRUE(merger.Merge(transaction, kept, duplicate, std::nullopt).Ok());

        // The kept account's own row stays where both had one.
        EXPECT_EQ(watches.GetWatch(transaction, kept, both).at("position_ms"), "1000");
        EXPECT_EQ(watches.GetWatch(transaction, kept, onlyDuplicate).at("position_ms"), "4000");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_watches"), "2");
    });
}

TEST(VideoWatchesTableTest, DeletingAPersonOrAVideoTakesTheRows) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoWatchesDelete", [&](Transaction& transaction) {
        VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "watches-delete-owner@example.com");
        const int64_t watcher = AddPerson(transaction, testDb, "watches-delete@example.com");
        const int64_t stays = AddVideo(transaction, testDb, owner, "Stays");
        const int64_t goes = AddVideo(transaction, testDb, owner, "Goes");
        watches.SaveProgress(transaction, watcher, stays, 1, false);
        watches.SaveProgress(transaction, owner, goes, 1, false);
        watches.SaveProgress(transaction, owner, stays, 1, false);

        transaction.RunSqlStatement("DELETE FROM videos WHERE id = $1::bigint", std::to_string(goes));
        transaction.RunSqlStatement("DELETE FROM people WHERE id = $1::bigint", std::to_string(watcher));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_watches"), "1");
        EXPECT_FALSE(watches.GetWatch(transaction, owner, stays).empty());
    });
}

}  // namespace
}  // namespace TableHelpers
