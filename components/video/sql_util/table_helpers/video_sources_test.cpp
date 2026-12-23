#include "sql_util/table_helpers/video_sources.h"

#include <stdexcept>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "db_schema/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using VideoTest::AddPerson;
using VideoTest::AddVideo;
using VideoTest::Column;

int64_t AddSource(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId, const std::string& ref) {
    return VideoSources(testDb.GetDatabaseHelper()).AddSource(transaction, {
        { "video_id", std::to_string(videoId) }, { "provider", "youtube" }, { "external_ref", ref } });
}

TEST(VideoSourcesTableTest, AddGetAndList) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SourcesAdd", [&](Transaction& transaction) {
        VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "sources-add@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t other = AddVideo(transaction, testDb, owner, "Two");
        const int64_t first = AddSource(transaction, testDb, video, "abcdefghijk");
        const int64_t second = sources.AddSource(transaction, {
            { "video_id", std::to_string(video) }, { "provider", "file" },
            { "external_ref", "https://cdn.example.com/a.mp4?sig=1%2F2" }, { "mime_type", "video/mp4" } });
        AddSource(transaction, testDb, other, "someoneelse");

        const KeyValueTable row = sources.GetSource(transaction, second);
        EXPECT_EQ(Column(row, "provider"), "file");
        EXPECT_EQ(Column(row, "external_ref"), "https://cdn.example.com/a.mp4?sig=1%2F2");
        EXPECT_EQ(Column(row, "mime_type"), "video/mp4");
        EXPECT_EQ(Column(row, "is_primary"), "f");

        // Oldest first is part of the call.
        const KeyValueTableArray rows = sources.ListForVideo(transaction, video);
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(Column(rows[0], "id"), std::to_string(first));
        EXPECT_EQ(Column(rows[1], "id"), std::to_string(second));
        EXPECT_TRUE(sources.GetSource(transaction, second + 1000).empty());
    });
}

// An ID made only of digits stays the string it was, leading zeros included.
TEST(VideoSourcesTableTest, AnAllDigitIdKeepsItsLeadingZeros) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SourcesDigits", [&](Transaction& transaction) {
        VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "sources-digits@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "Digits");
        const int64_t id = AddSource(transaction, testDb, video, "00123456789");
        ASSERT_TRUE(sources.SetPrimary(transaction, video, id));

        EXPECT_EQ(Column(sources.GetSource(transaction, id), "external_ref"), "00123456789");
        EXPECT_EQ(Column(sources.GetPrimary(transaction, video), "external_ref"), "00123456789");
        EXPECT_EQ(Column(sources.ListForVideo(transaction, video).at(0), "external_ref"), "00123456789");

        ASSERT_TRUE(sources.UpdateSource(transaction, id, { { "external_ref", "00000000007" } }));
        EXPECT_EQ(Column(sources.GetSource(transaction, id), "external_ref"), "00000000007");
    });
}

TEST(VideoSourcesTableTest, UpdateChangesTheSourceButNotItsVideoOrMark) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SourcesUpdate", [&](Transaction& transaction) {
        VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "sources-update@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t id = AddSource(transaction, testDb, video, "abcdefghijk");

        EXPECT_TRUE(sources.UpdateSource(transaction, id, {
            { "provider", "file" }, { "external_ref", "https://cdn.example.com/b.webm" },
            { "mime_type", "video/webm" } }));
        EXPECT_EQ(Column(sources.GetSource(transaction, id), "mime_type"), "video/webm");
        EXPECT_FALSE(sources.UpdateSource(transaction, id + 1000, { { "mime_type", "x" } }));
        EXPECT_THROW(sources.UpdateSource(transaction, id, { { "is_primary", "true" } }), std::invalid_argument);
        EXPECT_THROW(sources.UpdateSource(transaction, id, { { "video_id", "1" } }), std::invalid_argument);
    });
}

TEST(VideoSourcesTableTest, SetPrimaryMovesTheMark) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SourcesPrimary", [&](Transaction& transaction) {
        // As a real database has it: the harness builds tables without indexes.
        DbSchema::CreateVideoSourcesIndexes(transaction);
        VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "sources-primary@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t other = AddVideo(transaction, testDb, owner, "Two");
        const int64_t first = AddSource(transaction, testDb, video, "first-source");
        const int64_t second = AddSource(transaction, testDb, video, "second-source");
        const int64_t others = AddSource(transaction, testDb, other, "others-source");
        EXPECT_TRUE(sources.GetPrimary(transaction, video).empty());
        ASSERT_TRUE(sources.SetPrimary(transaction, other, others));

        auto primaryOf = [&](int64_t id) { return Column(sources.GetPrimary(transaction, id), "id"); };
        // Each way round, and onto the one that has it already.
        for (int64_t source : { first, second, first, first }) {
            ASSERT_TRUE(sources.SetPrimary(transaction, video, source));
            EXPECT_EQ(primaryOf(video), std::to_string(source));
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM video_sources WHERE video_id = $1::bigint AND is_primary",
                std::to_string(video)), "1");
        }
        EXPECT_EQ(primaryOf(other), std::to_string(others));
        EXPECT_EQ(sources.ListPrimaries(transaction).size(), 2u);

        // Another video's source, or none, changes nothing.
        EXPECT_FALSE(sources.SetPrimary(transaction, video, others));
        EXPECT_FALSE(sources.SetPrimary(transaction, video, others + 1000));
        EXPECT_EQ(primaryOf(video), std::to_string(first));
        EXPECT_EQ(primaryOf(other), std::to_string(others));
    });
}

TEST(VideoSourcesTableTest, Delete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SourcesDelete", [&](Transaction& transaction) {
        VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "sources-delete@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "One");
        const int64_t id = AddSource(transaction, testDb, video, "abcdefghijk");
        const int64_t kept = AddSource(transaction, testDb, video, "kept-source");

        EXPECT_TRUE(sources.DeleteSource(transaction, id));
        EXPECT_TRUE(sources.GetSource(transaction, id).empty());
        EXPECT_FALSE(sources.GetSource(transaction, kept).empty());
        EXPECT_FALSE(sources.DeleteSource(transaction, id));
    });
}

}  // namespace
}  // namespace TableHelpers
