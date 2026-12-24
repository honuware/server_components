#include "business_logic/video/video_details.h"

#include <map>
#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_saves.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_watches.h"
#include "test/src/util/counting_transaction.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using namespace VideoTest;

TEST(VideoDetailsTest, HowAVideoIsFiledAndWhatTheViewerDidWithIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoDetails", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t jenn = AddNamedPerson(transaction, testDb, "details-jenn@example.com", "Jenn", "Bruyer");
        const int64_t pj = AddNamedPerson(transaction, testDb, "details-pj@example.com", "PJ", "Perry");
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        const int64_t filed = AddVideo(transaction, testDb, jenn, "Filed");
        const int64_t plain = AddVideo(transaction, testDb, jenn, "Plain");
        FileVideo(transaction, testDb, filed, { pj, jenn }, rope, { "Rope", "Handstand" });
        TableHelpers::VideoWatches(db).SaveProgress(transaction, jenn, filed, 7000, true);
        TableHelpers::VideoSaves(db).Save(transaction, jenn, plain);
        TableHelpers::VideoWatches(db).SaveProgress(transaction, pj, plain, 300, false);

        CountingTransaction counted(transaction);
        std::map<int64_t, VideoDetails> details =
            LoadVideoDetails(counted, db, { filed, plain }, jenn);
        // Instructors, tags, categories, watches and saves: one query each.
        EXPECT_EQ(counted.GetStatementCount(), 5);
        ASSERT_EQ(details.size(), 2u);
        ASSERT_EQ(details[filed].instructors.size(), 2u);
        EXPECT_EQ(details[filed].instructors[0].id, pj);
        EXPECT_EQ(details[filed].instructors[0].name, "PJ Perry");
        EXPECT_EQ(details[filed].instructors[1].name, "Jenn Bruyer");
        ASSERT_TRUE(details[filed].category.has_value());
        EXPECT_EQ(details[filed].category->id, rope);
        EXPECT_EQ(details[filed].category->name, "Rope");
        ASSERT_EQ(details[filed].tags.size(), 2u);
        EXPECT_EQ(details[filed].tags[0].name, "Handstand");
        EXPECT_EQ(details[filed].tags[1].name, "Rope");
        EXPECT_TRUE(details[filed].finished);
        EXPECT_EQ(details[filed].positionMs, 7000);
        EXPECT_FALSE(details[filed].saved);

        EXPECT_TRUE(details[plain].instructors.empty());
        EXPECT_FALSE(details[plain].category.has_value());
        EXPECT_TRUE(details[plain].tags.empty());
        EXPECT_TRUE(details[plain].saved);
        // PJ's watching of it isn't Jenn's.
        EXPECT_FALSE(details[plain].finished);
        EXPECT_EQ(details[plain].positionMs, 0);

        // Signed out: how it's filed, and nobody's watching or saving.
        counted.ResetStatementCount();
        details = LoadVideoDetails(counted, db, { filed, plain }, std::nullopt);
        EXPECT_EQ(counted.GetStatementCount(), 3);
        EXPECT_EQ(details[filed].tags.size(), 2u);
        EXPECT_FALSE(details[filed].finished);
        EXPECT_FALSE(details[plain].saved);
        EXPECT_TRUE(LoadVideoDetails(transaction, db, {}, jenn).empty());
    });
}

}  // namespace
}  // namespace Video
