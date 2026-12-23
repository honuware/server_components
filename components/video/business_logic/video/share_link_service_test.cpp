#include "business_logic/video/share_link_service.h"

#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace Video {
namespace {

constexpr int64_t kStart = 1800000000000000;  // January 2027
constexpr int64_t kDay = 24LL * 60 * 60 * 1000000;

TEST(ShareLinkServiceTest, ATokenOpensItsVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareOpen", [&](Transaction& transaction) {
        ShareLinkService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "share-open@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "Mine", "ready", "link");
        const int64_t other = VideoTest::AddVideo(transaction, testDb, owner, "Other", "ready", "link");

        const auto link = service.Create(transaction, video, 0, owner);
        const auto otherLink = service.Create(transaction, other, 0, owner);
        ASSERT_TRUE(link.has_value() && otherLink.has_value());
        const auto found = service.FindVideo(transaction, link->token);
        ASSERT_TRUE(found.has_value());
        EXPECT_EQ(found->id, video);
        EXPECT_EQ(service.FindVideo(transaction, otherLink->token)->id, other);
        EXPECT_FALSE(service.Create(transaction, other + 1000, 0, owner).has_value());
    });
}

// 32 random bytes, fit for an address, and nowhere in the database.
TEST(ShareLinkServiceTest, TheTokenIsStoredOnlyAsAHash) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareHash", [&](Transaction& transaction) {
        ShareLinkService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "share-hash@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "Mine", "ready", "link");
        std::set<std::string> tokens;
        for (int i = 0; i < 5; ++i) {
            const std::string token = service.Create(transaction, video, 0, owner)->token;
            EXPECT_GE(token.size(), 43u);
            EXPECT_EQ(token.find_first_of("+/?&# "), std::string::npos);
            tokens.insert(token);
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM video_share_links l WHERE l::text LIKE '%' || $1 || '%'", token), "0");
        }
        EXPECT_EQ(tokens.size(), 5u);
        // The hash itself is no token.
        const std::string hash = transaction.RunSqlStatementReturningOneValue(
            "SELECT max(token_hash) FROM video_share_links");
        EXPECT_FALSE(service.FindVideo(transaction, hash).has_value());
    });
}

TEST(ShareLinkServiceTest, ALinkStopsWhenItExpires) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareExpiry", [&](Transaction& transaction) {
        ShareLinkService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "share-expiry@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "Mine", "ready", "link");
        std::string week;
        std::string always;
        {
            ScopedTestClock clock(transaction, kStart);
            week = service.Create(transaction, video, 7, owner)->token;
            always = service.Create(transaction, video, 0, owner)->token;
            EXPECT_TRUE(service.FindVideo(transaction, week).has_value());
        }
        {
            // An hour short of the week, and an hour past it.
            ScopedTestClock clock(transaction, kStart + 7 * kDay - kDay / 24);
            EXPECT_TRUE(service.FindVideo(transaction, week).has_value());
        }
        {
            ScopedTestClock clock(transaction, kStart + 7 * kDay + kDay / 24);
            EXPECT_FALSE(service.FindVideo(transaction, week).has_value());
            EXPECT_TRUE(service.FindVideo(transaction, always).has_value());
        }
        EXPECT_THROW(service.Create(transaction, video, -1, owner), std::invalid_argument);
        EXPECT_THROW(service.Create(transaction, video, 3651, owner), std::invalid_argument);
    });
}

TEST(ShareLinkServiceTest, ALinkStopsWhenItIsRevoked) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareRevoke", [&](Transaction& transaction) {
        ShareLinkService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "share-revoke@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "Mine", "ready", "link");
        const auto revoked = service.Create(transaction, video, 0, owner);
        const auto kept = service.Create(transaction, video, 0, owner);

        EXPECT_TRUE(service.Revoke(transaction, revoked->id));
        EXPECT_FALSE(service.FindVideo(transaction, revoked->token).has_value());
        EXPECT_TRUE(service.FindVideo(transaction, kept->token).has_value());
        EXPECT_TRUE(service.Revoke(transaction, revoked->id));
        EXPECT_FALSE(service.Revoke(transaction, kept->id + 1000));

        // Both stay in the list, so the page can show what was shared.
        std::set<int64_t> revokedIds;
        const std::vector<ShareLinkRecord> links = service.List(transaction, video);
        EXPECT_EQ(links.size(), 2u);
        for (const ShareLinkRecord& link : links) {
            if (link.revokedAtUs.has_value()) {
                revokedIds.insert(link.id);
            }
        }
        EXPECT_EQ(revokedIds, std::set<int64_t>{ revoked->id });
    });
}

TEST(ShareLinkServiceTest, ALinkFollowsItsVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareStates", [&](Transaction& transaction) {
        ShareLinkService service(testDb.GetDatabaseHelper());
        TableHelpers::Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "share-states@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "Mine", "draft", "private");
        const std::string token = service.Create(transaction, video, 0, owner)->token;
        for (const std::string status : { "draft", "ready", "archived" }) {
            for (const std::string visibility : { "private", "link", "signed_in", "permission", "public" }) {
                videos.UpdateVideo(transaction, video, { { "status", status }, { "visibility", visibility } });
                EXPECT_EQ(service.FindVideo(transaction, token).has_value(),
                    status == "ready" && visibility != "private") << status << ", " << visibility;
            }
        }
        videos.DeleteVideo(transaction, video);
        EXPECT_FALSE(service.FindVideo(transaction, token).has_value());
    });
}

TEST(ShareLinkServiceTest, WhatIsNoTokenFindsNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareUnknown", [&](Transaction& transaction) {
        ShareLinkService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "share-unknown@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "Mine", "ready", "link");
        const std::string token = service.Create(transaction, video, 0, owner)->token;
        for (const std::string& wrong : std::vector<std::string>{
                 "", "x", "'; DROP TABLE videos; --", std::string("a\0b", 3), std::string(100000, 'a'),
                 token + "x", token.substr(1), " " + token }) {
            EXPECT_FALSE(service.FindVideo(transaction, wrong).has_value());
        }
        EXPECT_TRUE(service.FindVideo(transaction, token).has_value());
    });
}

}  // namespace
}  // namespace Video
