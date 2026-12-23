#include "sql_util/table_helpers/video_share_links.h"

#include <optional>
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

TEST(VideoShareLinksTableTest, AddFindAndList) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LinksAdd", [&](Transaction& transaction) {
        VideoShareLinks links(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "links-add@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t other = AddVideo(transaction, testDb, owner, "Two");
        const int64_t dated = links.AddLink(transaction, video, "hash-dated", 5000, owner);
        const int64_t always = links.AddLink(transaction, video, "hash-always", std::nullopt, owner);
        links.AddLink(transaction, other, "hash-other", std::nullopt, owner);

        const KeyValueTable found = links.FindByHash(transaction, "hash-dated");
        EXPECT_EQ(Column(found, "id"), std::to_string(dated));
        EXPECT_EQ(Column(found, "video_id"), std::to_string(video));
        EXPECT_EQ(Column(found, "expires_at"), "5000");
        EXPECT_EQ(Column(found, "revoked_at"), "");
        EXPECT_EQ(Column(found, "created_by_person_id"), std::to_string(owner));
        EXPECT_EQ(Column(links.GetLink(transaction, always), "expires_at"), "");
        EXPECT_TRUE(links.FindByHash(transaction, "hash-nobody").empty());
        EXPECT_TRUE(links.FindByHash(transaction, "").empty());

        std::set<std::string> listed;
        for (const KeyValueTable& row : links.ListForVideo(transaction, video)) {
            listed.insert(Column(row, "id"));
        }
        EXPECT_EQ(listed, (std::set<std::string>{ std::to_string(dated), std::to_string(always) }));
    });
}

// Nothing above this class can leak a hash it is never given.
TEST(VideoShareLinksTableTest, NoRowCarriesTheHash) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LinksNoHash", [&](Transaction& transaction) {
        VideoShareLinks links(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "links-hash@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t id = links.AddLink(transaction, video, "hash-secret", std::nullopt, owner);

        KeyValueTableArray rows = links.ListForVideo(transaction, video);
        rows.push_back(links.GetLink(transaction, id));
        rows.push_back(links.FindByHash(transaction, "hash-secret"));
        ASSERT_EQ(rows.size(), 3u);
        for (const KeyValueTable& row : rows) {
            ASSERT_FALSE(row.empty());
            for (const auto& [column, value] : row) {
                EXPECT_NE(column, "token_hash");
                EXPECT_EQ(value.find("hash-secret"), std::string::npos) << column;
            }
        }
    });
}

TEST(VideoShareLinksTableTest, SetExpiresAt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LinksExpiry", [&](Transaction& transaction) {
        VideoShareLinks links(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "links-expiry@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t id = links.AddLink(transaction, video, "hash-expiry", 5000, owner);

        EXPECT_TRUE(links.SetExpiresAt(transaction, id, 7000));
        EXPECT_EQ(Column(links.GetLink(transaction, id), "expires_at"), "7000");
        EXPECT_TRUE(links.SetExpiresAt(transaction, id, std::nullopt));
        EXPECT_EQ(Column(links.GetLink(transaction, id), "expires_at"), "");
        EXPECT_FALSE(links.SetExpiresAt(transaction, id + 1000, 7000));
    });
}

TEST(VideoShareLinksTableTest, RevokeKeepsTheFirstTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LinksRevoke", [&](Transaction& transaction) {
        VideoShareLinks links(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "links-revoke@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t id = links.AddLink(transaction, video, "hash-revoke", std::nullopt, owner);
        const int64_t kept = links.AddLink(transaction, video, "hash-kept", std::nullopt, owner);

        EXPECT_TRUE(links.Revoke(transaction, id));
        EXPECT_NE(Column(links.GetLink(transaction, id), "revoked_at"), "");
        EXPECT_EQ(Column(links.GetLink(transaction, kept), "revoked_at"), "");

        transaction.RunSqlStatement(
            "UPDATE video_share_links SET revoked_at = 42 WHERE id = $1::bigint", std::to_string(id));
        EXPECT_TRUE(links.Revoke(transaction, id));
        EXPECT_EQ(Column(links.GetLink(transaction, id), "revoked_at"), "42");
        EXPECT_FALSE(links.Revoke(transaction, id + 1000));
    });
}

TEST(VideoShareLinksTableTest, Delete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LinksDelete", [&](Transaction& transaction) {
        VideoShareLinks links(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "links-delete@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t id = links.AddLink(transaction, video, "hash-delete", std::nullopt, owner);

        EXPECT_TRUE(links.DeleteLink(transaction, id));
        EXPECT_TRUE(links.GetLink(transaction, id).empty());
        EXPECT_FALSE(links.DeleteLink(transaction, id));
    });
}

}  // namespace
}  // namespace TableHelpers
