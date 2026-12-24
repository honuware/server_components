#include "business_logic/video/access_rule.h"

#include <set>
#include <string>
#include <utility>

#include <gtest/gtest.h>

namespace Video {
namespace {

VideoViewer SignedIn(int64_t personId, std::set<int64_t> permissionIds = {}) {
    VideoViewer viewer;
    viewer.personId = personId;
    viewer.permissionIds = std::move(permissionIds);
    return viewer;
}

WatchableAccess Published(const std::string& visibility, std::optional<int64_t> owner = 1) {
    return { owner, true, visibility, { 100 } };
}

TEST(AccessRuleTest, EachVisibilityOpensToItsOwnPeople) {
    const VideoViewer signedOut;
    EXPECT_TRUE(MayWatch(signedOut, Published("public")));
    EXPECT_TRUE(MayWatch(SignedIn(2), Published("signed_in")));
    EXPECT_TRUE(MayWatch(SignedIn(2, { 100 }), Published("permission")));
    for (const char* closed : { "private", "link", "signed_in", "permission", "", "everyone" }) {
        EXPECT_FALSE(MayWatch(signedOut, Published(closed))) << closed;
    }
    for (const char* closed : { "private", "link", "permission", "", "everyone" }) {
        EXPECT_FALSE(MayWatch(SignedIn(2, { 101 }), Published(closed))) << closed;
    }
}

TEST(AccessRuleTest, WhatIsNotPublishedOpensOnlyToTheOwnerAndManagers) {
    WatchableAccess hidden = Published("public");
    hidden.isPublished = false;
    VideoViewer manager = SignedIn(3);
    manager.holdsManageVideos = true;
    VideoViewer admin = SignedIn(4);
    admin.isAdmin = true;
    EXPECT_FALSE(MayWatch(VideoViewer(), hidden));
    EXPECT_FALSE(MayWatch(SignedIn(2, { 100 }), hidden));
    EXPECT_TRUE(MayWatch(SignedIn(1), hidden));
    EXPECT_TRUE(MayWatch(manager, hidden));
    EXPECT_TRUE(MayWatch(admin, hidden));
}

// Two empty IDs are not the same person.
TEST(AccessRuleTest, AThingWithoutAnOwnerIsNobodysOwn) {
    EXPECT_FALSE(MayWatch(VideoViewer(), Published("private", std::nullopt)));
    EXPECT_FALSE(MayWatch(SignedIn(2), Published("private", std::nullopt)));
}

}  // namespace
}  // namespace Video
