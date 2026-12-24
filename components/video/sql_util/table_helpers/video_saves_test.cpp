#include "sql_util/table_helpers/video_saves.h"

#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/person_merge/person_merge_helper.h"
#include "business_logic/person_merge/person_merge_rules.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using VideoTest::AddPerson;
using VideoTest::AddVideo;

TEST(VideoSavesTableTest, SaveUnsaveAndWhichAreSaved) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSavesSave", [&](Transaction& transaction) {
        VideoSaves saves(testDb.GetDatabaseHelper());
        const int64_t person = AddPerson(transaction, testDb, "saves-save@example.com");
        const int64_t other = AddPerson(transaction, testDb, "saves-other@example.com");
        const int64_t first = AddVideo(transaction, testDb, person, "First");
        const int64_t second = AddVideo(transaction, testDb, person, "Second");

        saves.Save(transaction, person, first);
        saves.Save(transaction, person, first);
        saves.Save(transaction, other, second);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_saves"), "2");
        // Only the person's own.
        EXPECT_THAT(saves.SavedAmong(transaction, person, { first, second }), ElementsAre(first));
        EXPECT_TRUE(saves.SavedAmong(transaction, person, {}).empty());

        EXPECT_FALSE(saves.Unsave(transaction, person, second));
        EXPECT_TRUE(saves.Unsave(transaction, person, first));
        EXPECT_TRUE(saves.SavedAmong(transaction, person, { first, second }).empty());
        EXPECT_THAT(saves.SavedAmong(transaction, other, { first, second }), ElementsAre(second));
    });
}

TEST(VideoSavesTableTest, MergingTwoAccountsLeavesOneRowForAVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSavesMerge", [&](Transaction& transaction) {
        VideoSaves saves(testDb.GetDatabaseHelper());
        VideoSavedViews views(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "saves-owner@example.com");
        const int64_t kept = AddPerson(transaction, testDb, "saves-kept@example.com");
        const int64_t duplicate = AddPerson(transaction, testDb, "saves-duplicate@example.com");
        const int64_t both = AddVideo(transaction, testDb, owner, "Both");
        const int64_t onlyDuplicate = AddVideo(transaction, testDb, owner, "Only the duplicate");
        saves.Save(transaction, kept, both);
        saves.Save(transaction, duplicate, both);
        saves.Save(transaction, duplicate, onlyDuplicate);
        views.AddView(transaction, kept, "Rope", R"({"stack":"category:1"})");
        views.AddView(transaction, duplicate, "Rope", R"({"stack":"category:2"})");
        views.AddView(transaction, duplicate, "New", R"({"stack":"new"})");

        PersonMerge::PersonMergeHelper merger(
            testDb.GetDatabaseHelper(), PersonMerge::PersonMergeRules::Framework());
        ASSERT_TRUE(merger.Merge(transaction, kept, duplicate, std::nullopt).Ok());

        EXPECT_THAT(saves.SavedAmong(transaction, kept, { both, onlyDuplicate }),
            ElementsAre(both, onlyDuplicate));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_saves"), "2");
        // A view both had named the same: the kept account's is the one left.
        const KeyValueTableArray rows = views.ListForPerson(transaction, kept);
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(rows[0].at("name"), "New");
        EXPECT_EQ(rows[1].at("stack"), R"({"stack":"category:1"})");
    });
}

TEST(VideoSavesTableTest, DeletingAPersonOrAVideoTakesTheRows) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSavesDelete", [&](Transaction& transaction) {
        VideoSaves saves(testDb.GetDatabaseHelper());
        VideoSavedViews views(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "saves-delete-owner@example.com");
        const int64_t saver = AddPerson(transaction, testDb, "saves-delete@example.com");
        const int64_t stays = AddVideo(transaction, testDb, owner, "Stays");
        const int64_t goes = AddVideo(transaction, testDb, owner, "Goes");
        saves.Save(transaction, saver, stays);
        saves.Save(transaction, owner, goes);
        saves.Save(transaction, owner, stays);
        views.AddView(transaction, saver, "Mine", "{}");

        transaction.RunSqlStatement("DELETE FROM videos WHERE id = $1::bigint", std::to_string(goes));
        transaction.RunSqlStatement("DELETE FROM people WHERE id = $1::bigint", std::to_string(saver));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_saves"), "1");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_saved_views"), "0");
    });
}

TEST(VideoSavesTableTest, AViewIsReachedOnlyByItsPerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSavedViews", [&](Transaction& transaction) {
        VideoSavedViews views(testDb.GetDatabaseHelper());
        const int64_t person = AddPerson(transaction, testDb, "views-person@example.com");
        const int64_t other = AddPerson(transaction, testDb, "views-other@example.com");
        const int64_t view = views.AddView(transaction, person, "Rope by Jenn", "{}");
        // Another person may use the same name.
        views.AddView(transaction, other, "Rope by Jenn", "{}");

        EXPECT_EQ(views.FindByName(transaction, person, "Rope by Jenn"), view);
        EXPECT_EQ(views.FindByName(transaction, person, "Other"), 0);
        EXPECT_FALSE(views.UpdateView(transaction, other, view, "Taken", "{}"));
        EXPECT_FALSE(views.DeleteView(transaction, other, view));
        EXPECT_TRUE(views.UpdateView(transaction, person, view, "Rope", R"({"stack":"new"})"));
        const KeyValueTableArray rows = views.ListForPerson(transaction, person);
        ASSERT_EQ(rows.size(), 1u);
        EXPECT_EQ(rows[0].at("name"), "Rope");
        EXPECT_EQ(rows[0].at("stack"), R"({"stack":"new"})");
        EXPECT_TRUE(views.DeleteView(transaction, person, view));
        EXPECT_TRUE(views.ListForPerson(transaction, person).empty());
        EXPECT_EQ(views.ListForPerson(transaction, other).size(), 1u);
    });
}

}  // namespace
}  // namespace TableHelpers
