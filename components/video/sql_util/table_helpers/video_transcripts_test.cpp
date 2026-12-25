#include "sql_util/table_helpers/video_transcripts.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// Each line as "language start-end words".
std::vector<std::string> Lines(
    Transaction& transaction, const VideoTranscripts& transcripts, int64_t videoId) {
    std::vector<std::string> lines;
    for (const KeyValueTable& row : transcripts.ListForVideo(transaction, videoId)) {
        lines.push_back(row.at("language") + " " + row.at("start_ms") + "-" + row.at("end_ms")
            + " " + row.at("words"));
    }
    return lines;
}

TEST(VideoTranscriptsTest, ReplaceListDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptsCrud", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        VideoTranscripts transcripts(db);
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "transcripts@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "One");
        const int64_t other = VideoTest::AddVideo(transaction, testDb, owner, "Two");
        EXPECT_THAT(Lines(transaction, transcripts, video), IsEmpty());

        // Read by when they start; two that start together as they were given.
        transcripts.ReplaceForVideo(transaction, video, "en", {
            { 900, 1000, "Then rest" }, { 0, 800, "Hollow body" }, { 900, 950, "Breathe" } });
        transcripts.ReplaceForVideo(transaction, other, "es", { { 5, 6, "Hola" } });
        EXPECT_THAT(Lines(transaction, transcripts, video), ElementsAre(
            "en 0-800 Hollow body", "en 900-1000 Then rest", "en 900-950 Breathe"));

        // In place of all it had, and only its own.
        transcripts.ReplaceForVideo(transaction, video, "pt-BR", { { 1, 2, "Oi" } });
        EXPECT_THAT(Lines(transaction, transcripts, video), ElementsAre("pt-BR 1-2 Oi"));
        EXPECT_THAT(Lines(transaction, transcripts, other), ElementsAre("es 5-6 Hola"));

        transcripts.ReplaceForVideo(transaction, video, "", {});
        EXPECT_THAT(Lines(transaction, transcripts, video), IsEmpty());
        transcripts.DeleteForVideo(transaction, other);
        EXPECT_THAT(Lines(transaction, transcripts, other), IsEmpty());
    });
}

// They travel as JSON, so what JSON and SQL give a meaning to must come back as it was.
TEST(VideoTranscriptsTest, WordsComeBackAsTheyWere) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptsWords", [&](Transaction& transaction) {
        VideoTranscripts transcripts(testDb.GetDatabaseHelper());
        const int64_t video = VideoTest::AddVideo(transaction, testDb,
            VideoTest::AddPerson(transaction, testDb, "words@example.com"), "One");
        const std::vector<std::string> given = {
            R"(She said "don't" \ {"a":1})", "Two\nlines\tand a tab", "Adho Mukha Vṛkṣāsana 🤸",
            "'); DROP TABLE videos; --", "now_us()" };
        std::vector<VideoTranscriptLine> lines;
        for (const std::string& words : given) {
            lines.push_back({ static_cast<int64_t>(lines.size()), 100, words });
        }
        transcripts.ReplaceForVideo(transaction, video, "en", lines);
        std::vector<std::string> kept;
        for (const KeyValueTable& row : transcripts.ListForVideo(transaction, video)) {
            kept.push_back(row.at("words"));
        }
        EXPECT_EQ(kept, given);
    });
}

TEST(VideoTranscriptsTest, GoesWithItsVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptsCascade", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "cascade@example.com");
        const int64_t gone = VideoTest::AddVideo(transaction, testDb, owner, "Gone");
        const int64_t kept = VideoTest::AddVideo(transaction, testDb, owner, "Kept");
        VideoTranscripts transcripts(db);
        transcripts.ReplaceForVideo(transaction, gone, "en", { { 0, 1, "A" }, { 1, 2, "B" } });
        transcripts.ReplaceForVideo(transaction, kept, "en", { { 0, 1, "C" } });
        ASSERT_TRUE(Videos(db).DeleteVideo(transaction, gone));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT string_agg(words, ',') FROM video_transcript_lines"), "C");
    });
}

}  // namespace
}  // namespace TableHelpers
