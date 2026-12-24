#include "business_logic/video/video_watch_service.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using ::testing::ElementsAre;
using TableHelpers::VideosFilter;
using namespace VideoTest;

// "Tag>Title" for each, or "Tag>" where nothing follows.
std::vector<std::string> Described(const std::optional<std::vector<NextVideo>>& next) {
    std::vector<std::string> described;
    if (!next.has_value()) {
        return { "may not watch" };
    }
    for (const NextVideo& item : *next) {
        described.push_back(item.tagName + ">" + (item.video.has_value() ? item.video->title : ""));
    }
    return described;
}

TEST(VideoNextTest, TheNextVideoUnderEachOrderedTagThatThePersonMayWatch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoNext", [&](Transaction& transaction) {
        TableHelpers::VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "next-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "next-member@example.com");
        const int64_t permission = AddPermission(transaction, testDb, "next_membership");
        const auto add = [&](const char* title, std::vector<std::string> tagNames) {
            const int64_t video = AddVideo(transaction, testDb, owner, title);
            FileVideo(transaction, testDb, video, {}, 0, tagNames);
            return video;
        };
        const int64_t one = add("One", { "Progression", "Warm-ups", "Loose" });
        const int64_t two = add("Two", { "Progression", "Loose" });
        const int64_t three = add("Three", { "Progression", "Warm-ups" });
        const int64_t unplaced = add("Unplaced", { "Progression" });
        LimitToPermission(transaction, testDb, two, permission);
        const int64_t progression = TagId(transaction, testDb, "Progression");
        const int64_t warmUps = TagId(transaction, testDb, "Warm-ups");
        const int64_t loose = TagId(transaction, testDb, "Loose");
        tags.SaveOrder(transaction, progression, { one, two, three });
        tags.SaveOrder(transaction, warmUps, { three, one });

        const VideoWatchService withMembership(testDb.GetDatabaseHelper(),
            VideosFilter::ForViewer(member, false, { permission }));
        const VideoWatchService visitor(testDb.GetDatabaseHelper(),
            VideosFilter::ForViewer(std::nullopt, false, {}));

        // Without a tag: every tag the video has a place under. Loose keeps no order.
        EXPECT_THAT(Described(withMembership.Next(transaction, one, std::nullopt)),
            ElementsAre("Progression>Two", "Warm-ups>"));
        // With one: that tag alone.
        EXPECT_THAT(Described(withMembership.Next(transaction, one, progression)),
            ElementsAre("Progression>Two"));
        EXPECT_THAT(Described(withMembership.Next(transaction, three, warmUps)),
            ElementsAre("Warm-ups>One"));
        // The last in the order has nothing after it.
        EXPECT_THAT(Described(withMembership.Next(transaction, three, progression)),
            ElementsAre("Progression>"));
        // A tag with no order, one the video doesn't have, and a video with no place.
        EXPECT_TRUE(withMembership.Next(transaction, one, loose)->empty());
        EXPECT_TRUE(withMembership.Next(transaction, two, warmUps)->empty());
        EXPECT_TRUE(withMembership.Next(transaction, unplaced, std::nullopt)->empty());

        // A visitor may not watch Two: the next one for them is the one after it.
        EXPECT_THAT(Described(visitor.Next(transaction, one, progression)),
            ElementsAre("Progression>Three"));
        // And is told nothing of what follows a video they may not watch.
        EXPECT_THAT(Described(visitor.Next(transaction, two, std::nullopt)),
            ElementsAre("may not watch"));
        EXPECT_THAT(Described(visitor.Next(transaction, one + 1000, std::nullopt)),
            ElementsAre("may not watch"));
    });
}

}  // namespace
}  // namespace Video
