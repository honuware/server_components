#include "sql_util/table_helpers/video_tags.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_instructors.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using VideoTest::AddPerson;
using VideoTest::AddVideo;

std::vector<std::string> Column(const KeyValueTableArray& rows, const std::string& column) {
    std::vector<std::string> values;
    for (const KeyValueTable& row : rows) {
        values.push_back(row.at(column));
    }
    return values;
}

TEST(VideoTagsTableTest, ATagIsOneWhateverItsCapitals) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsFind", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t handstand = tags.FindOrCreate(transaction, "Handstand");
        EXPECT_EQ(tags.FindOrCreate(transaction, "HANDSTAND"), handstand);
        // The first spelling stays.
        EXPECT_EQ(tags.GetTag(transaction, handstand).at("name"), "Handstand");
        EXPECT_EQ(tags.FindByName(transaction, "handstand"), handstand);
        EXPECT_EQ(tags.FindByName(transaction, "Rope"), 0);
        EXPECT_TRUE(tags.GetTag(transaction, handstand + 1000).empty());
        EXPECT_NE(tags.FindOrCreate(transaction, "Rope"), handstand);
    });
    // Outer spaces would make a second "Handstand": the table refuses them.
    testDb.RunInTransaction("VideoTagsSpaces", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        EXPECT_THROW(tags.FindOrCreate(transaction, " Handstand "), std::exception);
    });
}

TEST(VideoTagsTableTest, AVideosTagsAndTheirPositions) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsReplace", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "tags-replace@example.com");
        const int64_t first = AddVideo(transaction, testDb, owner, "First");
        const int64_t second = AddVideo(transaction, testDb, owner, "Second");
        const int64_t third = AddVideo(transaction, testDb, owner, "Third");
        const int64_t handstand = tags.FindOrCreate(transaction, "Handstand");
        const int64_t rope = tags.FindOrCreate(transaction, "Rope");
        for (int64_t video : { first, second, third }) {
            tags.ReplaceForVideo(transaction, video, { handstand, handstand });
        }
        tags.ReplaceForVideo(transaction, first, { handstand, rope });

        tags.SaveOrder(transaction, handstand, { second, first });
        KeyValueTableArray rows = tags.ListVideosOfTag(transaction, handstand);
        // The one without a position comes after those with one.
        EXPECT_THAT(Column(rows, "title"), ElementsAre("Second", "First", "Third"));
        EXPECT_THAT(Column(rows, "position"), ElementsAre("1", "2", ""));

        // Keeping a tag keeps the video's place under it; dropping one drops it.
        tags.ReplaceForVideo(transaction, first, { handstand });
        rows = tags.ListForVideos(transaction, { first, second });
        ASSERT_EQ(rows.size(), 2u);
        for (const KeyValueTable& row : rows) {
            EXPECT_EQ(row.at("name"), "Handstand");
            EXPECT_EQ(row.at("position"), row.at("video_id") == std::to_string(first) ? "2" : "1");
        }
        EXPECT_TRUE(tags.ListVideosOfTag(transaction, rope).empty());
        EXPECT_TRUE(tags.ListForVideos(transaction, {}).empty());

        // A new order replaces the old one whole.
        tags.SaveOrder(transaction, handstand, { third });
        EXPECT_THAT(Column(tags.ListVideosOfTag(transaction, handstand), "position"),
            ElementsAre("1", "", ""));
        tags.SaveOrder(transaction, handstand, {});
        EXPECT_THAT(Column(tags.ListVideosOfTag(transaction, handstand), "position"),
            ElementsAre("", "", ""));
    });
}

TEST(VideoTagsTableTest, ListCountsVideosAndSaysWhichAreOrdered) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsList", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "tags-list@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One", "draft", "private");
        const int64_t rope = tags.FindOrCreate(transaction, "Rope");
        const int64_t handstand = tags.FindOrCreate(transaction, "Handstand");
        tags.FindOrCreate(transaction, "Unused");
        tags.ReplaceForVideo(transaction, video, { rope, handstand });
        tags.SaveOrder(transaction, rope, { video });

        const KeyValueTableArray rows = tags.ListAll(transaction);
        EXPECT_THAT(Column(rows, "name"), ElementsAre("Handstand", "Rope", "Unused"));
        EXPECT_THAT(Column(rows, "video_count"), ElementsAre("1", "1", "0"));
        EXPECT_THAT(Column(rows, "ordered"), ElementsAre("f", "t", "f"));
    });
}

TEST(VideoTagsTableTest, RenameLockAndDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsDelete", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "tags-delete@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "Stays");
        const int64_t rope = tags.FindOrCreate(transaction, "Rope");
        tags.ReplaceForVideo(transaction, video, { rope });

        EXPECT_TRUE(tags.RenameTag(transaction, rope, "Aerial rope"));
        EXPECT_FALSE(tags.RenameTag(transaction, rope + 1000, "Nothing"));
        EXPECT_EQ(tags.GetTag(transaction, rope).at("name"), "Aerial rope");
        EXPECT_TRUE(tags.LockTag(transaction, rope));
        EXPECT_FALSE(tags.LockTag(transaction, rope + 1000));

        // Deleting a tag takes it off its videos and leaves the videos.
        EXPECT_TRUE(tags.DeleteTag(transaction, rope));
        EXPECT_FALSE(tags.DeleteTag(transaction, rope));
        EXPECT_TRUE(tags.ListForVideos(transaction, { video }).empty());
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "1");
    });
}

TEST(VideoTagsTableTest, MergingKeepsTheOrderOfTheTagThatStays) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsMerge", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "tags-merge@example.com");
        const int64_t inBoth = AddVideo(transaction, testDb, owner, "In both");
        const int64_t onlyStays = AddVideo(transaction, testDb, owner, "Only stays");
        const int64_t onlyGoes = AddVideo(transaction, testDb, owner, "Only goes");
        const int64_t stays = tags.FindOrCreate(transaction, "Handstand");
        const int64_t goes = tags.FindOrCreate(transaction, "Handstands");
        tags.ReplaceForVideo(transaction, inBoth, { stays, goes });
        tags.ReplaceForVideo(transaction, onlyStays, { stays });
        tags.ReplaceForVideo(transaction, onlyGoes, { goes });
        tags.SaveOrder(transaction, stays, { onlyStays, inBoth });
        tags.SaveOrder(transaction, goes, { inBoth, onlyGoes });

        tags.Merge(transaction, goes, stays);

        EXPECT_TRUE(tags.GetTag(transaction, goes).empty());
        const KeyValueTableArray rows = tags.ListVideosOfTag(transaction, stays);
        EXPECT_THAT(Column(rows, "title"), ElementsAre("Only stays", "In both", "Only goes"));
        EXPECT_THAT(Column(rows, "position"), ElementsAre("1", "2", ""));
    });
}

TEST(VideoTagsTableTest, DeletingAVideoTakesItsTagRowsAndLeavesTheTags) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsVideoDelete", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "tags-video@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "Gone");
        const int64_t rope = tags.FindOrCreate(transaction, "Rope");
        tags.ReplaceForVideo(transaction, video, { rope });
        transaction.RunSqlStatement("DELETE FROM videos WHERE id = $1::bigint", std::to_string(video));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_tag_assignments"), "0");
        EXPECT_FALSE(tags.GetTag(transaction, rope).empty());
    });
}

TEST(VideoTagsTableTest, AnInstructorsListLeavesOutWhatTheyMayNotSee) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTagsInstructor", [&](Transaction& transaction) {
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "tags-owner@example.com");
        const int64_t teacher = AddPerson(transaction, testDb, "tags-teacher@example.com");
        const int64_t open = AddVideo(transaction, testDb, owner, "Open", "ready", "public");
        const int64_t hidden = AddVideo(transaction, testDb, owner, "Hidden", "ready", "private");
        const int64_t taughtDraft = AddVideo(transaction, testDb, owner, "Taught draft", "draft", "private");
        VideoInstructors(testDb.GetDatabaseHelper()).Replace(transaction, taughtDraft, { teacher });
        const int64_t shared = tags.FindOrCreate(transaction, "Shared");
        const int64_t hiddenOnly = tags.FindOrCreate(transaction, "Hidden only");
        const int64_t draftOnly = tags.FindOrCreate(transaction, "Draft only");
        tags.FindOrCreate(transaction, "Unused");
        tags.ReplaceForVideo(transaction, open, { shared });
        tags.ReplaceForVideo(transaction, hidden, { shared, hiddenOnly });
        tags.ReplaceForVideo(transaction, taughtDraft, { draftOnly });
        // An order kept under a tag they never see changes nothing of theirs.
        tags.SaveOrder(transaction, hiddenOnly, { hidden });

        const KeyValueTableArray rows = tags.ListForInstructor(
            transaction, VideosFilter::ForViewer(teacher, false, {}), teacher);
        EXPECT_THAT(Column(rows, "name"), ElementsAre("Draft only", "Shared"));
        EXPECT_THAT(Column(rows, "video_count"), ElementsAre("1", "1"));
        EXPECT_THAT(Column(rows, "ordered"), ElementsAre("f", "f"));
        // Under a tag they do see, only the video they may watch is theirs to be told of.
        const VideosFilter asTeacher = VideosFilter::ForViewer(teacher, false, {});
        EXPECT_THAT(tags.VideoIdsShownTo(transaction, shared, asTeacher, teacher), ElementsAre(open));
        EXPECT_THAT(tags.VideoIdsShownTo(transaction, draftOnly, asTeacher, teacher), ElementsAre(taughtDraft));
        EXPECT_TRUE(tags.VideoIdsShownTo(transaction, hiddenOnly, asTeacher, teacher).empty());
        // The managing list has them all.
        EXPECT_THAT(Column(tags.ListAll(transaction), "video_count"), ElementsAre("1", "1", "2", "0"));
    });
}

}  // namespace
}  // namespace TableHelpers
