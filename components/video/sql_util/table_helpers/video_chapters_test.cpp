#include "sql_util/table_helpers/video_chapters.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;

KeyValueTable Chapter(int64_t videoId, int64_t startMs, const std::string& title) {
    return { { "video_id", std::to_string(videoId) }, { "start_ms", std::to_string(startMs) },
             { "title", title } };
}

std::string CountChapters(Transaction& transaction) {
    return transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_chapters");
}

TEST(VideoChaptersTableTest, AddListUpdateDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChaptersCrud", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        VideoChapters chapters(db);
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "chapters@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "One", "ready", "public");
        const int64_t other = VideoTest::AddVideo(transaction, testDb, owner, "Two", "ready", "public");
        const int64_t kind = ChapterKinds(db).AddKind(
            transaction, { { "name", "Warm-up" }, { "icon", "sun" }, { "sort_order", "9" } });
        const int64_t late = chapters.AddChapter(transaction, Chapter(video, 5000, "Late"));
        KeyValueTable early = Chapter(video, 0, "Early");
        early["chapter_kind_id"] = std::to_string(kind);
        chapters.AddChapter(transaction, early);
        chapters.AddChapter(transaction, Chapter(other, 100, "Elsewhere"));

        const KeyValueTableArray rows = chapters.ListForVideo(transaction, video);
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(rows[0].at("title"), "Early");
        EXPECT_EQ(rows[0].at("kind_name"), "Warm-up");
        EXPECT_EQ(rows[0].at("kind_icon"), "sun");
        EXPECT_EQ(rows[1].at("title"), "Late");
        EXPECT_EQ(rows[1].at("chapter_kind_id"), "");
        EXPECT_EQ(rows[1].at("kind_name"), "");
        EXPECT_EQ(chapters.CountOfKind(transaction, kind), 1);

        EXPECT_TRUE(chapters.UpdateChapter(transaction, late, { { "title", "Later" } }));
        EXPECT_FALSE(chapters.UpdateChapter(transaction, late + 1000, { { "title", "No" } }));
        EXPECT_EQ(chapters.ListForVideo(transaction, video)[1].at("title"), "Later");

        chapters.DeleteForVideo(transaction, video);
        EXPECT_TRUE(chapters.ListForVideo(transaction, video).empty());
        EXPECT_EQ(chapters.ListForVideo(transaction, other).size(), 1u);
        Videos(db).DeleteVideo(transaction, other);
        EXPECT_EQ(CountChapters(transaction), "0");
    });
}

TEST(VideoChaptersTableTest, KindsAddListUpdateDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterKindsCrud", [&](Transaction& transaction) {
        ChapterKinds kinds(testDb.GetDatabaseHelper());
        kinds.LockForWriting(transaction);
        const int64_t second = kinds.AddKind(transaction, { { "name", "B" }, { "sort_order", "2" } });
        const int64_t first = kinds.AddKind(transaction, { { "name", "C" }, { "sort_order", "1" } });
        std::vector<std::string> names;
        for (const KeyValueTable& row : kinds.ListAll(transaction)) {
            names.push_back(row.at("name"));
        }
        EXPECT_THAT(names, ElementsAre("C", "B"));
        EXPECT_TRUE(kinds.UpdateKind(transaction, second, { { "icon", "star" } }));
        EXPECT_EQ(kinds.GetKind(transaction, second).at("icon"), "star");
        EXPECT_FALSE(kinds.UpdateKind(transaction, second + 1000, { { "icon", "star" } }));
        EXPECT_TRUE(kinds.KeepKind(transaction, first));
        EXPECT_TRUE(kinds.LockKind(transaction, first));
        EXPECT_TRUE(kinds.DeleteKind(transaction, first));
        EXPECT_FALSE(kinds.DeleteKind(transaction, first));
        EXPECT_FALSE(kinds.KeepKind(transaction, first));
        EXPECT_FALSE(kinds.LockKind(transaction, first));
        EXPECT_TRUE(kinds.GetKind(transaction, first).empty());
    });
}

}  // namespace
}  // namespace TableHelpers
