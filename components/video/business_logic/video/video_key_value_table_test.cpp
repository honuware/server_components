#include "business_logic/video/video_key_value_table.h"

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_share_links.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

// Through the database, so the struct matches what a row really reads back as.
TEST(VideoKeyValueTableTest, AVideoComesBackAsItWas) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConvertVideo", [&](Transaction& transaction) {
        TableHelpers::Videos videos(testDb.GetDatabaseHelper());
        VideoRecord video;
        video.title = "007";
        video.description = "Line one\nLine two";
        video.ownerPersonId = VideoTest::AddPerson(transaction, testDb, "convert@example.com");
        video.status = "ready";
        video.visibility = "link";
        video.durationMs = 61000;

        const int64_t id = videos.AddVideo(transaction, VideoToKeyValueTable(video));
        const VideoRecord read = VideoFromKeyValueTable(videos.GetVideo(transaction, id));
        EXPECT_EQ(read.id, id);
        EXPECT_EQ(read.title, "007");
        EXPECT_EQ(read.description, video.description);
        EXPECT_EQ(read.ownerPersonId, video.ownerPersonId);
        EXPECT_EQ(read.status, "ready");
        EXPECT_EQ(read.visibility, "link");
        EXPECT_EQ(read.durationMs, 61000);
        EXPECT_GT(read.createdAtUs, 0);
        EXPECT_GT(read.updatedAtUs, 0);

        video.durationMs.reset();
        const int64_t unknown = videos.AddVideo(transaction, VideoToKeyValueTable(video));
        EXPECT_FALSE(VideoFromKeyValueTable(videos.GetVideo(transaction, unknown)).durationMs.has_value());
    });
}

TEST(VideoKeyValueTableTest, ASourceComesBackAsItWas) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConvertSource", [&](Transaction& transaction) {
        TableHelpers::VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "convert-source@example.com");
        VideoSourceRecord source;
        source.videoId = VideoTest::AddVideo(transaction, testDb, owner, "One");
        source.provider = "youtube";
        source.externalRef = "00123456789";
        source.mimeType = "";

        const int64_t id = sources.AddSource(transaction, VideoSourceToKeyValueTable(source));
        VideoSourceRecord read = VideoSourceFromKeyValueTable(sources.GetSource(transaction, id));
        EXPECT_EQ(read.id, id);
        EXPECT_EQ(read.videoId, source.videoId);
        EXPECT_EQ(read.provider, "youtube");
        EXPECT_EQ(read.externalRef, "00123456789");
        EXPECT_FALSE(read.isPrimary);
        sources.SetPrimary(transaction, source.videoId, id);
        EXPECT_TRUE(VideoSourceFromKeyValueTable(sources.GetSource(transaction, id)).isPrimary);
    });
}

TEST(VideoKeyValueTableTest, AShareLinksEmptyTimesAreNoTimes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConvertLink", [&](Transaction& transaction) {
        TableHelpers::VideoShareLinks links(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "convert-link@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "One");
        const int64_t id = links.AddLink(transaction, video, "hash-convert", std::nullopt, owner);

        ShareLinkRecord read = ShareLinkFromKeyValueTable(links.GetLink(transaction, id));
        EXPECT_EQ(read.id, id);
        EXPECT_EQ(read.videoId, video);
        EXPECT_EQ(read.createdByPersonId, owner);
        EXPECT_GT(read.createdAtUs, 0);
        EXPECT_FALSE(read.expiresAtUs.has_value());
        EXPECT_FALSE(read.revokedAtUs.has_value());

        links.SetExpiresAt(transaction, id, 9000);
        links.Revoke(transaction, id);
        read = ShareLinkFromKeyValueTable(links.GetLink(transaction, id));
        EXPECT_EQ(read.expiresAtUs, 9000);
        EXPECT_TRUE(read.revokedAtUs.has_value());
    });
}

TEST(VideoKeyValueTableTest, ACategoryAndAddedTimeComeBackOrAreNone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConvertFiling", [&](Transaction& transaction) {
        TableHelpers::Videos videos(testDb.GetDatabaseHelper());
        VideoRecord video;
        video.title = "Filed";
        video.ownerPersonId = VideoTest::AddPerson(transaction, testDb, "convert-filing@example.com");
        video.status = "ready";
        video.visibility = "public";
        video.categoryId = VideoTest::AddCategory(transaction, testDb, "Rope");
        video.addedAtUs = 1773144000000000;

        // What a save writes carries neither, so saving a video's own fields
        // leaves its filing alone; whoever files it writes the two columns.
        const KeyValueTable written = VideoToKeyValueTable(video);
        EXPECT_EQ(written.count("category_id"), 0u);
        EXPECT_EQ(written.count("added_at"), 0u);
        const int64_t id = videos.AddVideo(transaction, written);
        EXPECT_FALSE(VideoFromKeyValueTable(videos.GetVideo(transaction, id)).categoryId.has_value());
        ASSERT_TRUE(videos.UpdateVideo(transaction, id, {
            { "category_id", std::to_string(*video.categoryId) },
            { "added_at", std::to_string(*video.addedAtUs) } }));
        KeyValueTable row = videos.GetVideo(transaction, id);
        VideoRecord read = VideoFromKeyValueTable(row);
        EXPECT_EQ(read.categoryId, video.categoryId);
        EXPECT_EQ(read.addedAtUs, 1773144000000000);

        // A row read by a query from before the columns: neither is there, and nothing else moves.
        row.erase("category_id");
        row.erase("added_at");
        read = VideoFromKeyValueTable(row);
        EXPECT_FALSE(read.categoryId.has_value());
        EXPECT_FALSE(read.addedAtUs.has_value());
        EXPECT_EQ(read.title, "Filed");

        // And a video with neither.
        video.categoryId.reset();
        video.addedAtUs.reset();
        const int64_t unfiled = videos.AddVideo(transaction, VideoToKeyValueTable(video));
        read = VideoFromKeyValueTable(videos.GetVideo(transaction, unfiled));
        EXPECT_FALSE(read.categoryId.has_value());
        EXPECT_FALSE(read.addedAtUs.has_value());
    });
}

}  // namespace
}  // namespace Video
