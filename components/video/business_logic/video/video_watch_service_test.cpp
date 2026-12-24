#include "business_logic/video/video_watch_service.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "sql_util/table_helpers/video_watches.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using TableHelpers::VideosFilter;
using Outcome = LibraryChange::Outcome;
using namespace VideoTest;

VideoWatchService ServiceFor(
    TestDatabaseUtil& testDb, std::optional<int64_t> personId,
    std::vector<int64_t> permissionIds = {}) {
    return VideoWatchService(
        testDb.GetDatabaseHelper(), VideosFilter::ForViewer(personId, false, std::move(permissionIds)));
}

std::vector<std::string> Titles(const std::vector<VideoRecord>& videos) {
    std::vector<std::string> titles;
    for (const VideoRecord& video : videos) {
        titles.push_back(video.title);
    }
    return titles;
}

void SetDuration(Transaction& transaction, int64_t videoId, int64_t durationMs) {
    transaction.RunSqlStatement("UPDATE videos SET duration_ms = $2::bigint WHERE id = $1::bigint",
        std::to_string(videoId), std::to_string(durationMs));
}

TEST(VideoWatchServiceTest, FinishedAtNinetyPercentAndStaysFinished) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchProgress", [&](Transaction& transaction) {
        TableHelpers::VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "watch-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "watch-member@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "Ten minutes");
        SetDuration(transaction, video, 600000);
        VideoWatchService service = ServiceFor(testDb, member);
        const auto finishedAt = [&] {
            return watches.GetWatch(transaction, member, video).at("finished_at");
        };

        EXPECT_TRUE(service.SaveProgress(transaction, video, 539999, std::nullopt));
        EXPECT_EQ(finishedAt(), "");
        // The player's idea of the length doesn't count when the video has one.
        EXPECT_TRUE(service.SaveProgress(transaction, video, 539999, 1000));
        EXPECT_EQ(finishedAt(), "");
        EXPECT_TRUE(service.SaveProgress(transaction, video, 540000, std::nullopt));
        EXPECT_NE(finishedAt(), "");
        // Watching again moves the position and leaves it finished.
        EXPECT_TRUE(service.SaveProgress(transaction, video, 2000, std::nullopt));
        EXPECT_NE(finishedAt(), "");
        EXPECT_EQ(watches.GetWatch(transaction, member, video).at("position_ms"), "2000");

        // Without a length of its own, the player's is used; with neither, it is
        // never finished by watching.
        const int64_t unknown = AddVideo(transaction, testDb, owner, "Unknown length");
        EXPECT_TRUE(service.SaveProgress(transaction, unknown, 999999, std::nullopt));
        EXPECT_EQ(watches.GetWatch(transaction, member, unknown).at("finished_at"), "");
        EXPECT_TRUE(service.SaveProgress(transaction, unknown, 90, 100));
        EXPECT_NE(watches.GetWatch(transaction, member, unknown).at("finished_at"), "");
        // A negative position is the start.
        const int64_t another = AddVideo(transaction, testDb, owner, "Another");
        EXPECT_TRUE(service.SaveProgress(transaction, another, -5, std::nullopt));
        EXPECT_EQ(watches.GetWatch(transaction, member, another).at("position_ms"), "0");
    });
}

TEST(VideoWatchServiceTest, MarkAsWatchedCanBeUndone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchMark", [&](Transaction& transaction) {
        TableHelpers::VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "mark-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "mark-member@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "Marked");
        VideoWatchService service = ServiceFor(testDb, member);

        EXPECT_TRUE(service.MarkWatched(transaction, video, true));
        EXPECT_NE(watches.GetWatch(transaction, member, video).at("finished_at"), "");
        EXPECT_TRUE(service.MarkWatched(transaction, video, false));
        EXPECT_EQ(watches.GetWatch(transaction, member, video).at("finished_at"), "");
    });
}

TEST(VideoWatchServiceTest, NothingIsKeptForAVisitorOrAVideoTheyMayNotWatch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchRefused", [&](Transaction& transaction) {
        const int64_t owner = AddPerson(transaction, testDb, "refused-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "refused-member@example.com");
        const int64_t open = AddVideo(transaction, testDb, owner, "Open");
        const int64_t closed = AddVideo(transaction, testDb, owner, "Closed", "ready", "private");
        const int64_t draft = AddVideo(transaction, testDb, owner, "Draft", "draft", "public");

        VideoWatchService visitor = ServiceFor(testDb, std::nullopt);
        EXPECT_TRUE(visitor.MayWatch(transaction, open));
        EXPECT_FALSE(visitor.SaveProgress(transaction, open, 1000, std::nullopt));
        EXPECT_FALSE(visitor.MarkWatched(transaction, open, true));
        EXPECT_FALSE(visitor.Save(transaction, open));
        EXPECT_FALSE(visitor.Unsave(transaction, open));
        EXPECT_THAT(visitor.ContinueWatching(transaction, 20), IsEmpty());
        EXPECT_THAT(visitor.Saved(transaction, 20), IsEmpty());
        EXPECT_EQ(visitor.SaveView(transaction, std::nullopt, "Mine", "{}").outcome, Outcome::NotFound);
        EXPECT_EQ(visitor.DeleteView(transaction, 1).outcome, Outcome::NotFound);
        EXPECT_TRUE(visitor.Views(transaction).empty());

        VideoWatchService service = ServiceFor(testDb, member);
        for (int64_t video : { closed, draft, draft + 1000 }) {
            EXPECT_FALSE(service.MayWatch(transaction, video));
            EXPECT_FALSE(service.SaveProgress(transaction, video, 1000, std::nullopt));
            EXPECT_FALSE(service.MarkWatched(transaction, video, true));
            EXPECT_FALSE(service.Save(transaction, video));
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT (SELECT count(*) FROM video_watches) + (SELECT count(*) FROM video_saves)"), "0");
    });
}

// The watch page opens any video for its owner and for whoever manages videos
// (VideoAccessPolicy::CanView), so their position, mark and save are kept there too.
TEST(VideoWatchServiceTest, KeptForTheOwnerAndAManagerOnAVideoOnlyTheyMayOpen) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchOwnOrManaged", [&](Transaction& transaction) {
        TableHelpers::VideoWatches watches(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "kept-owner@example.com");
        const int64_t manager = AddPerson(transaction, testDb, "kept-manager@example.com");
        const int64_t member = AddPerson(transaction, testDb, "kept-member@example.com");
        const std::vector<int64_t> videos = {
            AddVideo(transaction, testDb, owner, "Draft", "draft", "public"),
            AddVideo(transaction, testDb, owner, "Archived", "archived", "signed_in"),
            AddVideo(transaction, testDb, owner, "By link", "ready", "link"),
            AddVideo(transaction, testDb, owner, "Private", "ready", "private"),
        };
        const int64_t after = AddVideo(transaction, testDb, owner, "After");
        const int64_t tag = TagId(transaction, testDb, "Kept");
        for (int64_t video : videos) {
            FileVideo(transaction, testDb, video, {}, 0, { "Kept" });
        }
        FileVideo(transaction, testDb, after, {}, 0, { "Kept" });
        std::vector<int64_t> order = videos;
        order.push_back(after);
        TableHelpers::VideoTags(testDb.GetDatabaseHelper()).SaveOrder(transaction, tag, order);

        VideoWatchService asOwner = ServiceFor(testDb, owner);
        VideoWatchService asManager(
            testDb.GetDatabaseHelper(), VideosFilter::ForViewer(manager, true, {}));
        VideoWatchService asMember = ServiceFor(testDb, member);
        for (int64_t video : videos) {
            SCOPED_TRACE(video);
            for (const auto& [service, person] :
                 { std::pair{ &asOwner, owner }, std::pair{ &asManager, manager } }) {
                SCOPED_TRACE(person);
                EXPECT_TRUE(service->MayWatch(transaction, video));
                EXPECT_TRUE(service->SaveProgress(transaction, video, 1000, std::nullopt));
                EXPECT_EQ(watches.GetWatch(transaction, person, video).at("position_ms"), "1000");
                EXPECT_TRUE(service->MarkWatched(transaction, video, true));
                EXPECT_NE(watches.GetWatch(transaction, person, video).at("finished_at"), "");
                EXPECT_TRUE(service->Save(transaction, video));
                // What follows is still only what a list would offer them: never
                // a draft, an archived video or a `link` one, and so the private
                // one, which is `ready` and theirs to see, and after it the last.
                const auto next = service->Next(transaction, video, tag);
                ASSERT_TRUE(next.has_value());
                ASSERT_EQ(next->size(), 1u);
                ASSERT_TRUE(next->at(0).video.has_value());
                EXPECT_EQ(next->at(0).video->title, video == videos.back() ? "After" : "Private");
            }
            // Nobody else, as before.
            EXPECT_FALSE(asMember.MayWatch(transaction, video));
            EXPECT_FALSE(asMember.SaveProgress(transaction, video, 1000, std::nullopt));
            EXPECT_FALSE(asMember.MarkWatched(transaction, video, true));
            EXPECT_FALSE(asMember.Save(transaction, video));
            EXPECT_FALSE(asMember.Next(transaction, video, tag).has_value());
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT (SELECT count(*) FROM video_watches) + (SELECT count(*) FROM video_saves)"), "16");
    });
}

// Someone who may no longer watch a video doesn't see it in what they saved or
// started. It's there again when they may.
TEST(VideoWatchServiceTest, SavedAndStartedFollowWhatThePersonMayWatch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchLists", [&](Transaction& transaction) {
        const int64_t owner = AddPerson(transaction, testDb, "lists-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "lists-member@example.com");
        const int64_t other = AddPerson(transaction, testDb, "lists-other@example.com");
        const int64_t permission = AddPermission(transaction, testDb, "lists_membership");
        const int64_t first = AddVideo(transaction, testDb, owner, "First");
        const int64_t second = AddVideo(transaction, testDb, owner, "Second");
        const int64_t members = AddVideo(transaction, testDb, owner, "Members");
        const int64_t finished = AddVideo(transaction, testDb, owner, "Finished");
        LimitToPermission(transaction, testDb, members, permission);
        SetDuration(transaction, finished, 1000);

        VideoWatchService withMembership = ServiceFor(testDb, member, { permission });
        for (int64_t video : { first, members, second }) {
            EXPECT_TRUE(withMembership.SaveProgress(transaction, video, 500, std::nullopt));
            EXPECT_TRUE(withMembership.Save(transaction, video));
            // Each a moment after the one before, so the order is known.
            transaction.RunSqlStatement(
                "UPDATE video_watches SET last_watched_at = id * 1000 + 1000000");
            transaction.RunSqlStatement("UPDATE video_saves SET created_at = id * 1000 + 1000000");
        }
        EXPECT_TRUE(withMembership.SaveProgress(transaction, finished, 1000, std::nullopt));
        // Somebody else's are somebody else's.
        VideoWatchService others = ServiceFor(testDb, other);
        EXPECT_TRUE(others.SaveProgress(transaction, first, 9, std::nullopt));
        EXPECT_THAT(others.Saved(transaction, 20), IsEmpty());

        // Last watched first, without the one they finished; last saved first.
        EXPECT_THAT(Titles(withMembership.ContinueWatching(transaction, 20)),
            ElementsAre("Second", "Members", "First"));
        EXPECT_THAT(Titles(withMembership.Saved(transaction, 20)),
            ElementsAre("Second", "Members", "First"));
        EXPECT_THAT(Titles(withMembership.Saved(transaction, 1)), ElementsAre("Second"));

        // The membership ends: the video is gone from both, and its rows stay.
        VideoWatchService lapsed = ServiceFor(testDb, member);
        EXPECT_THAT(Titles(lapsed.ContinueWatching(transaction, 20)), ElementsAre("Second", "First"));
        EXPECT_THAT(Titles(lapsed.Saved(transaction, 20)), ElementsAre("Second", "First"));
        // They can still take it off their list, unseen as it is.
        EXPECT_TRUE(lapsed.Unsave(transaction, first));
        EXPECT_THAT(Titles(lapsed.Saved(transaction, 20)), ElementsAre("Second"));
        // And it is there again when they may.
        EXPECT_THAT(Titles(withMembership.ContinueWatching(transaction, 20)),
            ElementsAre("Second", "Members", "First"));
        EXPECT_THAT(Titles(withMembership.Saved(transaction, 20)), ElementsAre("Second", "Members"));
    });
}

TEST(VideoWatchServiceTest, AViewIsNamedRenamedAndDeletedByItsPerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchViews", [&](Transaction& transaction) {
        const int64_t member = AddPerson(transaction, testDb, "views-member@example.com");
        const int64_t other = AddPerson(transaction, testDb, "views-someone@example.com");
        VideoWatchService service = ServiceFor(testDb, member);
        VideoWatchService others = ServiceFor(testDb, other);

        const LibraryChange saved = service.SaveView(transaction, std::nullopt, " Rope by Jenn ", "one");
        ASSERT_EQ(saved.outcome, Outcome::Done);
        EXPECT_EQ(service.SaveView(transaction, std::nullopt, "Rope by Jenn", "two").outcome,
            Outcome::Invalid);
        EXPECT_EQ(service.SaveView(transaction, std::nullopt, "", "two").outcome, Outcome::Invalid);
        EXPECT_EQ(service.SaveView(transaction, std::nullopt, "  ", "two").message, "Give the view a name.");
        EXPECT_EQ(service.SaveView(transaction, std::nullopt, "Rope by Jenn", "two").message,
            "You already have a view with that name.");
        for (const std::string& bad : { std::string("Two\nlines"), std::string("Cut \xE2\x82 short") }) {
            const LibraryChange refused = service.SaveView(transaction, std::nullopt, bad, "two");
            EXPECT_EQ(refused.outcome, Outcome::Invalid) << bad;
            EXPECT_EQ(refused.field, "name") << bad;
            EXPECT_EQ(refused.message, "The name has a character that can't be saved.") << bad;
        }
        EXPECT_EQ(service.SaveView(transaction, std::nullopt, std::string(61, 'a'), "two").outcome,
            Outcome::Invalid);
        // Renamed, and its stack replaced, under the same ID.
        EXPECT_EQ(service.SaveView(transaction, saved.id, "Rope", "two").id, saved.id);
        KeyValueTableArray views = service.Views(transaction);
        ASSERT_EQ(views.size(), 1u);
        EXPECT_EQ(views[0].at("name"), "Rope");
        EXPECT_EQ(views[0].at("stack"), "two");

        // Nobody else reads, changes or deletes it.
        EXPECT_TRUE(others.Views(transaction).empty());
        EXPECT_EQ(others.SaveView(transaction, saved.id, "Taken", "x").outcome, Outcome::NotFound);
        EXPECT_EQ(others.DeleteView(transaction, saved.id).outcome, Outcome::NotFound);
        EXPECT_EQ(others.SaveView(transaction, std::nullopt, "Rope", "theirs").outcome, Outcome::Done);
        EXPECT_EQ(service.Views(transaction).size(), 1u);

        EXPECT_EQ(service.DeleteView(transaction, saved.id).outcome, Outcome::Done);
        EXPECT_EQ(service.DeleteView(transaction, saved.id).outcome, Outcome::NotFound);
        EXPECT_TRUE(service.Views(transaction).empty());

        // Thirty at most.
        for (size_t i = 0; i < VideoWatchService::kMaxViewsPerPerson; ++i) {
            ASSERT_EQ(service.SaveView(
                transaction, std::nullopt, "View " + std::to_string(i), "s").outcome, Outcome::Done);
        }
        EXPECT_EQ(service.SaveView(transaction, std::nullopt, "One more", "s").outcome,
            Outcome::Conflict);
    });
}

}  // namespace
}  // namespace Video
