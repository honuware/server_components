#include "sql_util/table_helpers/video_categories.h"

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
using VideoTest::AddPerson;
using VideoTest::AddVideo;

std::vector<std::string> Names(const KeyValueTableArray& rows) {
    std::vector<std::string> names;
    for (const KeyValueTable& row : rows) {
        names.push_back(row.at("name"));
    }
    return names;
}

TEST(VideoCategoriesTableTest, AddGetFindAndRename) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoCategoriesAdd", [&](Transaction& transaction) {
        VideoCategories categories(testDb.GetDatabaseHelper());
        const int64_t rope = categories.AddCategory(transaction, "Rope");

        EXPECT_EQ(categories.GetCategory(transaction, rope).at("name"), "Rope");
        EXPECT_TRUE(categories.GetCategory(transaction, rope + 1000).empty());
        // Whatever its capitals.
        EXPECT_EQ(categories.FindByName(transaction, "rOPE"), rope);
        EXPECT_EQ(categories.FindByName(transaction, "Fabric"), 0);
        EXPECT_THROW(categories.AddCategory(transaction, "ROPE"), std::exception);
    });
    testDb.RunInTransaction("VideoCategoriesRename", [&](Transaction& transaction) {
        VideoCategories categories(testDb.GetDatabaseHelper());
        const int64_t rope = categories.AddCategory(transaction, "Rope");
        EXPECT_TRUE(categories.RenameCategory(transaction, rope, "Silks"));
        EXPECT_FALSE(categories.RenameCategory(transaction, rope + 1000, "Nothing"));
        EXPECT_EQ(categories.GetCategory(transaction, rope).at("name"), "Silks");
    });
}

TEST(VideoCategoriesTableTest, ListIsInOrderWithEachCategorysVideos) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoCategoriesList", [&](Transaction& transaction) {
        VideoCategories categories(testDb.GetDatabaseHelper());
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t rope = categories.AddCategory(transaction, "Rope");
        const int64_t fabric = categories.AddCategory(transaction, "Fabric");
        const int64_t owner = AddPerson(transaction, testDb, "categories-list@example.com");
        // A draft counts: the managing list is of every video.
        const int64_t video = AddVideo(transaction, testDb, owner, "Climb", "draft", "private");
        videos.UpdateVideo(transaction, video, { { "category_id", std::to_string(rope) } });
        EXPECT_EQ(videos.GetVideo(transaction, video).at("category_id"), std::to_string(rope));

        KeyValueTableArray rows = categories.ListAll(transaction);
        EXPECT_THAT(Names(rows), ElementsAre("Rope", "Fabric"));
        EXPECT_EQ(rows[0].at("video_count"), "1");
        EXPECT_EQ(rows[1].at("video_count"), "0");
        EXPECT_EQ(categories.CountVideos(transaction, rope), 1);
        EXPECT_EQ(categories.CountVideos(transaction, fabric), 0);

        categories.SaveOrder(transaction, { fabric, rope });
        EXPECT_THAT(Names(categories.ListAll(transaction)), ElementsAre("Fabric", "Rope"));

        // An empty category_id takes the video out of its category.
        videos.UpdateVideo(transaction, video, { { "category_id", "" } });
        EXPECT_EQ(videos.GetVideo(transaction, video).at("category_id"), "");
        EXPECT_EQ(categories.CountVideos(transaction, rope), 0);
    });
}

TEST(VideoCategoriesTableTest, LockAndDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoCategoriesDelete", [&](Transaction& transaction) {
        VideoCategories categories(testDb.GetDatabaseHelper());
        const int64_t rope = categories.AddCategory(transaction, "Rope");
        EXPECT_TRUE(categories.LockCategory(transaction, rope));
        EXPECT_FALSE(categories.LockCategory(transaction, rope + 1000));
        EXPECT_TRUE(categories.DeleteCategory(transaction, rope));
        EXPECT_FALSE(categories.DeleteCategory(transaction, rope));
        EXPECT_TRUE(categories.ListAll(transaction).empty());
    });
}

TEST(VideoCategoriesTableTest, ANameHasNoOuterSpaces) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoCategoriesSpaces", [&](Transaction& transaction) {
        VideoCategories categories(testDb.GetDatabaseHelper());
        EXPECT_THROW(categories.AddCategory(transaction, " Rope"), std::exception);
    });
}

}  // namespace
}  // namespace TableHelpers
