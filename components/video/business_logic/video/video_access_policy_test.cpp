#include "business_logic/video/video_access_policy.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

constexpr int64_t kOwner = 10;
constexpr int64_t kSomeone = 11;
constexpr int64_t kGold = 100;
constexpr int64_t kSilver = 101;

const std::vector<std::string> kStatuses = { "draft", "ready", "archived" };
const std::vector<std::string> kVisibilities = {
    "private", "link", "signed_in", "permission", "public" };

struct NamedViewer {
    std::string name;
    VideoViewer viewer;
    // The visibilities of a `ready` video this viewer may watch.
    std::set<std::string> readyVisibilities;
    // Whether they may watch drafts and archived videos, and so everything.
    bool everything = false;
};

VideoViewer SignedIn(int64_t personId, std::set<int64_t> permissionIds = {}) {
    VideoViewer viewer;
    viewer.personId = personId;
    viewer.permissionIds = std::move(permissionIds);
    return viewer;
}

std::vector<NamedViewer> Viewers(int64_t ownerId, int64_t someoneId, int64_t gold, int64_t silver) {
    VideoViewer manager = SignedIn(someoneId);
    manager.holdsManageVideos = true;
    VideoViewer admin = SignedIn(someoneId);
    admin.isAdmin = true;
    return {
        { "signed out", VideoViewer(), { "public" } },
        { "signed in", SignedIn(someoneId), { "public", "signed_in" } },
        { "holds another permission", SignedIn(someoneId, { silver }), { "public", "signed_in" } },
        { "holds the permission", SignedIn(someoneId, { silver, gold }),
          { "public", "signed_in", "permission" } },
        { "owner", SignedIn(ownerId), {}, true },
        { "manager", manager, {}, true },
        { "admin", admin, {}, true },
    };
}

// Every viewer against every visibility and every status.
TEST(VideoAccessPolicyTest, EveryViewerEveryVisibilityEveryStatus) {
    int checked = 0;
    for (const NamedViewer& who : Viewers(kOwner, kSomeone, kGold, kSilver)) {
        for (const std::string& status : kStatuses) {
            for (const std::string& visibility : kVisibilities) {
                VideoRecord video;
                video.ownerPersonId = kOwner;
                video.status = status;
                video.visibility = visibility;
                if (visibility == "permission") {
                    video.permissionIds = { kGold };
                }
                const bool expected = who.everything
                    || (status == "ready" && who.readyVisibilities.count(visibility) != 0);
                EXPECT_EQ(VideoAccessPolicy::CanView(who.viewer, video), expected)
                    << who.name << ", " << status << ", " << visibility;
                ++checked;
            }
        }
    }
    EXPECT_EQ(checked, 7 * 3 * 5);
}

TEST(VideoAccessPolicyTest, AnyOneOfTheListedPermissionsIsEnough) {
    VideoRecord video;
    video.ownerPersonId = kOwner;
    video.status = "ready";
    video.visibility = "permission";
    EXPECT_FALSE(VideoAccessPolicy::CanView(SignedIn(kSomeone, { kGold }), video));
    video.permissionIds = { kGold, kSilver };
    EXPECT_TRUE(VideoAccessPolicy::CanView(SignedIn(kSomeone, { kSilver }), video));
    // The list counts only with that visibility.
    video.visibility = "private";
    EXPECT_FALSE(VideoAccessPolicy::CanView(SignedIn(kSomeone, { kGold }), video));
}

TEST(VideoAccessPolicyTest, WhatItDoesNotKnowIsRefused) {
    VideoRecord video;
    video.ownerPersonId = kOwner;
    video.status = "ready";
    video.visibility = "everyone";
    EXPECT_FALSE(VideoAccessPolicy::CanView(SignedIn(kSomeone), video));
    video.visibility = "public";
    video.status = "";
    EXPECT_FALSE(VideoAccessPolicy::CanView(SignedIn(kSomeone), video));
}

TEST(VideoAccessPolicyTest, AShareLinkOpensAReadyVideoThatIsNotPrivate) {
    for (const std::string& status : kStatuses) {
        for (const std::string& visibility : kVisibilities) {
            VideoRecord video;
            video.status = status;
            video.visibility = visibility;
            EXPECT_EQ(VideoAccessPolicy::CanViewThroughShareLink(video),
                status == "ready" && visibility != "private") << status << ", " << visibility;
        }
    }
}

// The SQL behind the lists says the same, less what a list never shows.
TEST(VideoAccessPolicyTest, TheListFilterAgrees) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PolicyAndList", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TableHelpers::Videos videos(db);
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "policy-owner@example.com");
        const int64_t someone = VideoTest::AddPerson(transaction, testDb, "policy-someone@example.com");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "policy_gold");
        const int64_t silver = VideoTest::AddPermission(transaction, testDb, "policy_silver");
        std::vector<VideoRecord> all;
        for (const std::string& status : kStatuses) {
            for (const std::string& visibility : kVisibilities) {
                const int64_t id = VideoTest::AddVideo(
                    transaction, testDb, owner, status + " " + visibility, status, visibility);
                // Listed for every video: only `permission` ones may read it.
                TableHelpers::VideoAccessPermissions(db).AddPermission(transaction, id, gold);
                all.push_back(VideoFromKeyValueTable(videos.GetVideo(transaction, id)));
                all.back().permissionIds = { gold };
            }
        }
        for (const NamedViewer& who : Viewers(owner, someone, gold, silver)) {
            std::set<int64_t> listed;
            for (const KeyValueTable& row : videos.ListAll(transaction,
                     TableHelpers::VideosFilter::ForViewer(
                         who.viewer.personId, who.viewer.ManagesVideos(),
                         { who.viewer.permissionIds.begin(), who.viewer.permissionIds.end() }))) {
                listed.insert(VideoFromKeyValueTable(row).id);
            }
            for (const VideoRecord& video : all) {
                EXPECT_EQ(listed.count(video.id) != 0,
                    VideoAccessPolicy::CanView(who.viewer, video)
                        && video.status == "ready" && video.visibility != "link")
                    << who.name << ", " << video.title;
            }
            // And the SQL for one video someone is watching says exactly the same.
            const TableHelpers::VideosFilter filter = TableHelpers::VideosFilter::ForViewer(
                who.viewer.personId, who.viewer.ManagesVideos(),
                { who.viewer.permissionIds.begin(), who.viewer.permissionIds.end() });
            ExecParamsHelper params;
            const std::string watch = TableHelpers::VideoWatchCondition(filter, params);
            std::set<int64_t> opened;
            for (const KeyValueTable& row :
                 transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
                     "SELECT v.id FROM videos v WHERE " + watch, params)) {
                opened.insert(std::stoll(row.at("id")));
            }
            for (const VideoRecord& video : all) {
                EXPECT_EQ(opened.count(video.id) != 0,
                    VideoAccessPolicy::CanView(who.viewer, video))
                    << "watching: " << who.name << ", " << video.title;
            }
        }
    });
}

class FixedPermissions : public EffectivePermissionsProvider {
public:
    explicit FixedPermissions(std::vector<int64_t> ids) : ids_(std::move(ids)) {}
    std::vector<int64_t> GetEffectivePermissionIds(
        Transaction&, DatabaseHelper, int64_t) const override { return ids_; }

private:
    std::vector<int64_t> ids_;
};

TEST(VideoAccessPolicyTest, TheViewerComesFromTheProvider) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PolicyViewer", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t person = VideoTest::AddPerson(transaction, testDb, "policy-viewer@example.com");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "policy_viewer_gold");

        // No manage_videos in the database: nobody holds it.
        VideoViewer viewer = MakeSignedInViewer(
            transaction, db, FixedPermissions({ gold, gold }), person, /*isAdmin=*/false);
        EXPECT_EQ(viewer.personId, person);
        EXPECT_EQ(viewer.permissionIds, std::set<int64_t>{ gold });
        EXPECT_FALSE(viewer.ManagesVideos());

        const int64_t manage = VideoTest::AddPermission(transaction, testDb, "manage_videos");
        EXPECT_FALSE(MakeSignedInViewer(
            transaction, db, FixedPermissions({ gold }), person, false).ManagesVideos());
        EXPECT_TRUE(MakeSignedInViewer(
            transaction, db, FixedPermissions({ gold, manage }), person, false).ManagesVideos());
        EXPECT_TRUE(MakeSignedInViewer(
            transaction, db, FixedPermissions({}), person, /*isAdmin=*/true).ManagesVideos());
    });
}

}  // namespace
}  // namespace Video
