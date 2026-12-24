#include "sql_util/table_helpers/videos.h"

#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_share_links.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using ::testing::UnorderedElementsAre;
using VideoTest::AddPermission;
using VideoTest::AddPerson;
using VideoTest::AddVideo;
using VideoTest::Column;

std::vector<std::string> Titles(const KeyValueTableArray& rows) {
    std::vector<std::string> titles;
    for (const KeyValueTable& row : rows) {
        titles.push_back(Column(row, "title"));
    }
    return titles;
}

void SetCreatedAt(Transaction& transaction, int64_t videoId, int64_t createdAt) {
    transaction.RunSqlStatement("UPDATE videos SET created_at = $2::bigint WHERE id = $1::bigint",
        std::to_string(videoId), std::to_string(createdAt));
}

TEST(VideosTableTest, AddAndGet) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosAdd", [&](Transaction& transaction) {
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "videos-add@example.com");

        const int64_t id = videos.AddVideo(transaction, {
            { "title", "Hips & \"shoulders\" — 10%" },
            { "description", "Two\nlines" },
            { "owner_person_id", std::to_string(owner) },
            { "status", "ready" },
            { "visibility", "signed_in" },
            { "duration_ms", "90500" },
        });

        const KeyValueTable row = videos.GetVideo(transaction, id);
        EXPECT_EQ(Column(row, "title"), "Hips & \"shoulders\" — 10%");
        EXPECT_EQ(Column(row, "description"), "Two\nlines");
        EXPECT_EQ(Column(row, "owner_person_id"), std::to_string(owner));
        EXPECT_EQ(Column(row, "status"), "ready");
        EXPECT_EQ(Column(row, "visibility"), "signed_in");
        EXPECT_EQ(Column(row, "duration_ms"), "90500");
        EXPECT_TRUE(videos.GetVideo(transaction, id + 1000).empty());
    });
}

TEST(VideosTableTest, AnEmptyLengthIsUnknown) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosNoLength", [&](Transaction& transaction) {
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "videos-length@example.com");
        const int64_t id = videos.AddVideo(transaction, {
            { "title", "T" }, { "owner_person_id", std::to_string(owner) }, { "duration_ms", "" } });
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "duration_ms"), "");

        ASSERT_TRUE(videos.UpdateVideo(transaction, id, { { "duration_ms", "5000" } }));
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "duration_ms"), "5000");
        ASSERT_TRUE(videos.UpdateVideo(transaction, id, { { "duration_ms", "" } }));
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "duration_ms"), "");
    });
}

TEST(VideosTableTest, UpdateChangesWhatItIsGivenAndStampsTheTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosUpdate", [&](Transaction& transaction) {
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "videos-update@example.com");
        const int64_t id = AddVideo(transaction, testDb, owner, "Before");
        const int64_t other = AddVideo(transaction, testDb, owner, "Other");
        transaction.RunSqlStatement("UPDATE videos SET updated_at = 1");

        ASSERT_TRUE(videos.UpdateVideo(transaction, id, {
            { "title", "After" }, { "status", "archived" } }));

        const KeyValueTable row = videos.GetVideo(transaction, id);
        EXPECT_EQ(Column(row, "title"), "After");
        EXPECT_EQ(Column(row, "status"), "archived");
        EXPECT_EQ(Column(row, "visibility"), "public");
        EXPECT_GT(std::stoll(Column(row, "updated_at")), 1);
        EXPECT_EQ(Column(videos.GetVideo(transaction, other), "title"), "Other");
        EXPECT_EQ(Column(videos.GetVideo(transaction, other), "updated_at"), "1");

        EXPECT_FALSE(videos.UpdateVideo(transaction, id + 1000, { { "title", "Nobody's" } }));
        EXPECT_THROW(videos.UpdateVideo(transaction, id, { { "created_at", "1" } }), std::invalid_argument);
        EXPECT_THROW(videos.UpdateVideo(transaction, id, { { "id", "1" } }), std::invalid_argument);
    });
}

// Text that looks like SQL is text.
TEST(VideosTableTest, ATitleThatLooksLikeSqlIsStoredAsTyped) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosSqlTitle", [&](Transaction& transaction) {
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "videos-sql@example.com");
        const int64_t id = AddVideo(transaction, testDb, owner, "now_us()");
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "title"), "now_us()");
        for (const std::string title : { "now_us()", "NULL", "'; DROP TABLE videos; --" }) {
            videos.UpdateVideo(transaction, id, { { "title", title } });
            EXPECT_EQ(Column(videos.GetVideo(transaction, id), "title"), title);
        }
    });
}

TEST(VideosTableTest, DeleteTakesItsRowsInTheOtherThreeTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosDelete", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        Videos videos(db);
        VideoSources sources(db);
        VideoAccessPermissions permissions(db);
        VideoShareLinks links(db);
        const int64_t owner = AddPerson(transaction, testDb, "videos-delete@example.com");
        const int64_t permission = AddPermission(transaction, testDb, "videos_delete");
        const int64_t gone = AddVideo(transaction, testDb, owner, "Gone");
        const int64_t kept = AddVideo(transaction, testDb, owner, "Kept");
        for (int64_t video : { gone, kept }) {
            sources.AddSource(transaction, { { "video_id", std::to_string(video) },
                { "provider", "youtube" }, { "external_ref", "abcdefghijk" } });
            permissions.AddPermission(transaction, video, permission);
            links.AddLink(transaction, video, "hash-" + std::to_string(video), std::nullopt, owner);
        }

        EXPECT_TRUE(videos.DeleteVideo(transaction, gone));

        EXPECT_TRUE(videos.GetVideo(transaction, gone).empty());
        EXPECT_TRUE(sources.ListForVideo(transaction, gone).empty());
        EXPECT_TRUE(permissions.ListForVideo(transaction, gone).empty());
        EXPECT_TRUE(links.ListForVideo(transaction, gone).empty());
        EXPECT_FALSE(videos.GetVideo(transaction, kept).empty());
        EXPECT_EQ(sources.ListForVideo(transaction, kept).size(), 1u);
        EXPECT_EQ(permissions.ListForVideo(transaction, kept).size(), 1u);
        EXPECT_EQ(links.ListForVideo(transaction, kept).size(), 1u);
        EXPECT_FALSE(videos.DeleteVideo(transaction, gone));
    });
}

TEST(VideosTableTest, ListPageIsNewestFirstWithTheIdAsTheTieBreak) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosListOrder", [&](Transaction& transaction) {
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "videos-order@example.com");
        const int64_t newest = AddVideo(transaction, testDb, owner, "Newest");
        const int64_t tieOne = AddVideo(transaction, testDb, owner, "Tie, added first");
        const int64_t tieTwo = AddVideo(transaction, testDb, owner, "Tie, added second");
        const int64_t oldest = AddVideo(transaction, testDb, owner, "Oldest");
        SetCreatedAt(transaction, newest, 3000);
        SetCreatedAt(transaction, tieOne, 2000);
        SetCreatedAt(transaction, tieTwo, 2000);
        SetCreatedAt(transaction, oldest, 1000);

        int64_t total = 0;
        EXPECT_THAT(Titles(videos.ListPage(transaction, VideosFilter::Everything(), 1, 2, &total)),
            ElementsAre("Newest", "Tie, added second"));
        EXPECT_EQ(total, 4);
        EXPECT_THAT(Titles(videos.ListPage(transaction, VideosFilter::Everything(), 2, 2, &total)),
            ElementsAre("Tie, added first", "Oldest"));
        EXPECT_THAT(Titles(videos.ListAll(transaction, VideosFilter::Everything())),
            ElementsAre("Newest", "Tie, added second", "Tie, added first", "Oldest"));

        // Past the end there's nothing, and the total still says how many.
        total = 0;
        EXPECT_TRUE(videos.ListPage(transaction, VideosFilter::Everything(), 3, 2, &total).empty());
        EXPECT_EQ(total, 4);
        EXPECT_THROW(videos.ListPage(transaction, VideosFilter::Everything(), 0, 2), std::invalid_argument);
        EXPECT_THROW(videos.ListPage(transaction, VideosFilter::Everything(), 1, 0), std::invalid_argument);
    });
}

TEST(VideosTableTest, ListPageOffersEachViewerTheirOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosListViewer", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        Videos videos(db);
        VideoAccessPermissions access(db);
        const int64_t owner = AddPerson(transaction, testDb, "videos-viewer-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "videos-viewer@example.com");
        const int64_t gold = AddPermission(transaction, testDb, "videos_gold");
        const int64_t silver = AddPermission(transaction, testDb, "videos_silver");
        for (const char* visibility : { "public", "signed_in", "permission", "link", "private" }) {
            for (const char* status : { "ready", "draft", "archived" }) {
                const std::string title = std::string(visibility) + (std::string(status) == "ready" ? "" : status);
                const int64_t id = AddVideo(transaction, testDb, owner, title, status, visibility);
                if (std::string(visibility) == "permission") {
                    access.AddPermission(transaction, id, gold);
                }
            }
        }
        auto offered = [&](const VideosFilter& filter) {
            int64_t total = -1;
            const KeyValueTableArray rows = videos.ListPage(transaction, filter, 1, 100, &total);
            EXPECT_EQ(total, static_cast<int64_t>(rows.size()));
            return Titles(rows);
        };

        EXPECT_THAT(offered(VideosFilter::ForViewer(std::nullopt, false, {})),
            UnorderedElementsAre("public"));
        EXPECT_THAT(offered(VideosFilter::ForViewer(member, false, {})),
            UnorderedElementsAre("public", "signed_in"));
        EXPECT_THAT(offered(VideosFilter::ForViewer(member, false, { silver })),
            UnorderedElementsAre("public", "signed_in"));
        EXPECT_THAT(offered(VideosFilter::ForViewer(member, false, { silver, gold })),
            UnorderedElementsAre("public", "signed_in", "permission"));
        EXPECT_THAT(offered(VideosFilter::ForViewer(owner, false, {})),
            UnorderedElementsAre("public", "signed_in", "permission", "private"));
        EXPECT_THAT(offered(VideosFilter::ForViewer(member, true, {})),
            UnorderedElementsAre("public", "signed_in", "permission", "private"));
        EXPECT_EQ(offered(VideosFilter::Everything()).size(), 15u);
    });
}

TEST(VideosTableTest, AnEmptyCategoryOrAddedTimeIsNone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosNoFiling", [&](Transaction& transaction) {
        Videos videos(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "videos-filing@example.com");
        const int64_t id = videos.AddVideo(transaction, {
            { "title", "T" }, { "owner_person_id", std::to_string(owner) },
            { "category_id", "" }, { "added_at", "" } });
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "category_id"), "");
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "added_at"), "");

        const std::string category = transaction.RunSqlStatementReturningOneValue(
            "INSERT INTO video_categories (name, sort_order) VALUES ('Rope', 1) RETURNING id");
        ASSERT_TRUE(videos.UpdateVideo(transaction, id, {
            { "category_id", category }, { "added_at", "1773144000000000" } }));
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "category_id"), category);
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "added_at"), "1773144000000000");
        // The page's rows carry both, as the one video does.
        const KeyValueTableArray listed = videos.ListAll(transaction, VideosFilter::Everything());
        ASSERT_EQ(listed.size(), 1u);
        EXPECT_EQ(Column(listed[0], "category_id"), category);
        EXPECT_EQ(Column(listed[0], "added_at"), "1773144000000000");

        ASSERT_TRUE(videos.UpdateVideo(transaction, id, { { "category_id", "" }, { "added_at", "" } }));
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "category_id"), "");
        EXPECT_EQ(Column(videos.GetVideo(transaction, id), "added_at"), "");
    });
}

TEST(VideosTableTest, AListOfIdsIsWrittenAsPostgresReadsAnArray) {
    EXPECT_EQ(BigintArrayText({}), "{}");
    EXPECT_EQ(BigintArrayText({ 7 }), "{7}");
    EXPECT_EQ(BigintArrayText({ 1, -2, 9000000000 }), "{1,-2,9000000000}");
}

}  // namespace
}  // namespace TableHelpers
