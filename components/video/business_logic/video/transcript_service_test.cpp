#include "business_logic/video/transcript_service.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using Outcome = LibraryChange::Outcome;

Transcript InEnglish(std::vector<TableHelpers::VideoTranscriptLine> lines) {
    return { "en", std::move(lines) };
}

int64_t AddAVideo(Transaction& transaction, TestDatabaseUtil& testDb) {
    return VideoTest::AddVideo(transaction, testDb,
        VideoTest::AddPerson(transaction, testDb, "transcript-service@example.com"), "One");
}

TEST(TranscriptServiceTest, ReplaceLoadAndLeaveNone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptReplace", [&](Transaction& transaction) {
        TranscriptService service(testDb.GetDatabaseHelper());
        const int64_t video = AddAVideo(transaction, testDb);
        EXPECT_TRUE(service.Load(transaction, video).lines.empty());
        EXPECT_EQ(service.Load(transaction, video).language, "");

        // Any order, overlapping, and a line of no length: all of them happen.
        const LibraryChange saved = service.Replace(transaction, video,
            InEnglish({ { 500, 900, " Second " }, { 0, 700, "First" }, { 900, 900, "Third" } }));
        EXPECT_EQ(saved.outcome, Outcome::Done);
        EXPECT_EQ(saved.id, video);
        const Transcript kept = service.Load(transaction, video);
        EXPECT_EQ(kept.language, "en");
        ASSERT_EQ(kept.lines.size(), 3u);
        EXPECT_EQ(kept.lines[0].words, "First");
        EXPECT_EQ(kept.lines[1].words, "Second");
        EXPECT_EQ(kept.lines[1].startMs, 500);
        EXPECT_EQ(kept.lines[1].endMs, 900);

        EXPECT_EQ(service.Replace(transaction, video, {}).outcome, Outcome::Done);
        EXPECT_TRUE(service.Load(transaction, video).lines.empty());
    });
}

TEST(TranscriptServiceTest, WhatIsWrongIsNamedAndNothingChanges) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptWrong", [&](Transaction& transaction) {
        TranscriptService service(testDb.GetDatabaseHelper());
        const int64_t video = AddAVideo(transaction, testDb);
        ASSERT_EQ(service.Replace(transaction, video, InEnglish({ { 0, 1, "Kept" } })).outcome,
            Outcome::Done);
        const TableHelpers::VideoTranscriptLine good = { 0, 1, "Good" };
        const std::vector<std::pair<Transcript, std::string>> wrong = {
            { InEnglish({ good, { -1, 5, "Early" } }), "lines[1].start_ms" },
            { InEnglish({ good, { 5, 4, "Backwards" } }), "lines[1].end_ms" },
            { InEnglish({ good, { 5, 6, " \n " } }), "lines[1].text" },
            { InEnglish({ { 5, 6, std::string("a\0b", 3) } }), "lines[0].text" },
            { InEnglish({ { 5, 6, "\xff" } }), "lines[0].text" },
            { InEnglish({ { 5, 6, std::string(TranscriptService::kMaxLineLength + 1, 'a') } }),
              "lines[0].text" },
            { InEnglish(std::vector<TableHelpers::VideoTranscriptLine>(
                  TranscriptService::kMaxLines + 1, good)), "lines" },
            { { "", { good } }, "language" },
            { { "English (US)", { good } }, "language" },
        };
        for (const auto& [transcript, field] : wrong) {
            const LibraryChange change = service.Replace(transaction, video, transcript);
            EXPECT_EQ(change.outcome, Outcome::Invalid) << field;
            EXPECT_EQ(change.field, field);
            EXPECT_FALSE(change.message.empty()) << field;
        }
        EXPECT_EQ(service.Replace(transaction, video + 1000, {}).outcome, Outcome::NotFound);
        ASSERT_EQ(service.Load(transaction, video).lines.size(), 1u);
        EXPECT_EQ(service.Load(transaction, video).lines[0].words, "Kept");
    });
}

TEST(TranscriptServiceTest, TheLongestTranscriptIsSaved) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptLongest", [&](Transaction& transaction) {
        TranscriptService service(testDb.GetDatabaseHelper());
        const int64_t video = AddAVideo(transaction, testDb);
        std::vector<TableHelpers::VideoTranscriptLine> lines;
        for (size_t i = 0; i < TranscriptService::kMaxLines; ++i) {
            const auto start = static_cast<int64_t>(i) * 1500;
            lines.push_back({ start, start + 1500, "Press through the shoulders" });
        }
        lines[0].words = std::string(TranscriptService::kMaxLineLength, 'a');
        EXPECT_EQ(service.Replace(transaction, video, InEnglish(lines)).outcome, Outcome::Done);
        EXPECT_EQ(service.Load(transaction, video).lines.size(), TranscriptService::kMaxLines);
    });
}

TEST(TranscriptServiceTest, LanguageTags) {
    for (const char* good : { "en", "pt-BR", "zh-Hant-TW", "es-419", "haw" }) {
        EXPECT_TRUE(IsLanguageTag(good)) << good;
    }
    for (const char* bad : { "", "e", "-", "en-", "-en", "en--US", "en_US", "en US", "4n",
             "englishhh", "español", "en-aaaaaaaa-aaaaaaaa-aaaaaaaa-aaaaaaaa" }) {
        EXPECT_FALSE(IsLanguageTag(bad)) << bad;
    }
}

}  // namespace
}  // namespace Video
