#include "sql_util/table_helpers/video_access_permissions.h"

#include <set>
#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using VideoTest::AddPerson;
using VideoTest::AddVideo;
using VideoTest::Column;

std::set<std::string> PermissionsOf(
    Transaction& transaction, const VideoAccessPermissions& access, int64_t videoId) {
    std::set<std::string> ids;
    for (const KeyValueTable& row : access.ListForVideo(transaction, videoId)) {
        ids.insert(Column(row, "permission_id"));
    }
    return ids;
}

TEST(VideoAccessPermissionsTableTest, AddReadAndDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AccessAdd", [&](Transaction& transaction) {
        VideoAccessPermissions access(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "access-add@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "access_gold");
        const int64_t silver = VideoTest::AddPermission(transaction, testDb, "access_silver");

        const int64_t id = access.AddPermission(transaction, video, gold);
        access.AddPermission(transaction, video, silver);

        const KeyValueTable row = access.GetById(transaction, id);
        EXPECT_EQ(Column(row, "video_id"), std::to_string(video));
        EXPECT_EQ(Column(row, "permission_id"), std::to_string(gold));
        EXPECT_EQ(access.ListAll(transaction).size(), 2u);

        EXPECT_TRUE(access.DeletePermission(transaction, video, gold));
        EXPECT_FALSE(access.DeletePermission(transaction, video, gold));
        EXPECT_TRUE(access.GetById(transaction, id).empty());
        EXPECT_EQ(PermissionsOf(transaction, access, video),
                  std::set<std::string>{ std::to_string(silver) });
    });
}

TEST(VideoAccessPermissionsTableTest, ReplaceMakesTheListExactlyWhatItIsGiven) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AccessReplace", [&](Transaction& transaction) {
        VideoAccessPermissions access(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "access-replace@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t other = AddVideo(transaction, testDb, owner, "Two");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "replace_gold");
        const int64_t silver = VideoTest::AddPermission(transaction, testDb, "replace_silver");
        const int64_t bronze = VideoTest::AddPermission(transaction, testDb, "replace_bronze");
        access.Replace(transaction, other, { gold });

        access.Replace(transaction, video, { gold, silver });
        EXPECT_EQ(PermissionsOf(transaction, access, video),
                  (std::set<std::string>{ std::to_string(gold), std::to_string(silver) }));

        // One stays, one goes, one comes, and one is given twice.
        access.Replace(transaction, video, { bronze, silver, bronze });
        EXPECT_EQ(access.ListForVideo(transaction, video).size(), 2u);
        EXPECT_EQ(PermissionsOf(transaction, access, video),
                  (std::set<std::string>{ std::to_string(bronze), std::to_string(silver) }));

        access.Replace(transaction, video, {});
        EXPECT_TRUE(access.ListForVideo(transaction, video).empty());
        EXPECT_EQ(PermissionsOf(transaction, access, other),
                  std::set<std::string>{ std::to_string(gold) });
    });
}

}  // namespace
}  // namespace TableHelpers
