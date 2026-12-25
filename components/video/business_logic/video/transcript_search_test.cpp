#include "business_logic/video/transcript_search.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using TableHelpers::VideosFilter;

VideosFilter Visitor() { return VideosFilter::ForViewer(std::nullopt, false, {}); }

// A test's own videos and its searches, on default settings unless told.
struct Site {
    Transaction& transaction;
    TestDatabaseUtil& testDb;
    int64_t owner = VideoTest::AddPerson(transaction, testDb, "search-owner@example.com");
    VideoLibrarySettings settings = {};

    // A video whose lines start a second apart.
    int64_t Add(
        const std::string& title, const std::vector<std::string>& lines,
        const std::string& visibility = "public", const std::string& status = "ready") {
        const int64_t video =
            VideoTest::AddVideo(transaction, testDb, owner, title, status, visibility);
        std::vector<TableHelpers::VideoTranscriptLine> said;
        for (const std::string& words : lines) {
            const auto start = static_cast<int64_t>(said.size()) * 1000;
            said.push_back({ start, start + 900, words });
        }
        TableHelpers::VideoTranscripts(testDb.GetDatabaseHelper())
            .ReplaceForVideo(transaction, video, "en", said);
        return video;
    }

    TranscriptMatches Find(const std::string& text, const VideosFilter& viewer = Visitor()) {
        return TranscriptSearch(testDb.GetDatabaseHelper(), settings)
            .Find(transaction, viewer, text);
    }

    // "title@start" for each line found.
    std::vector<std::string> Places(
        const std::string& text, const VideosFilter& viewer = Visitor()) {
        std::vector<std::string> places;
        for (const TranscriptMatch& match : Find(text, viewer).matches) {
            places.push_back(match.video.title + "@" + std::to_string(match.line.startMs));
        }
        return places;
    }

    std::vector<std::string> NothingFoundFor() {
        std::vector<std::string> searches;
        for (const SearchTotal& item :
             TranscriptSearch(testDb.GetDatabaseHelper(), settings).FoundNothing(transaction).items) {
            searches.push_back(item.words + ":" + std::to_string(item.count));
        }
        return searches;
    }
};

TEST(VideoTranscriptSearchTest, FindsEveryWordInALineWhateverItsForm) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchWords", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        site.Add("Class", { "Kick up to a handstand.", "The hollow body holds you.",
            "Your body, kept hollow!", "Don't lock it: foot-to-hand next.", "Then Vṛkṣāsana, the tree." });
        EXPECT_THAT(site.Places("HANDSTAND"), ElementsAre("Class@0"));
        EXPECT_THAT(site.Places("handst"), ElementsAre("Class@0"));      // its beginning
        EXPECT_THAT(site.Places("handstands"), ElementsAre("Class@0"));  // its stem
        EXPECT_THAT(site.Places("kicking"), ElementsAre("Class@0"));
        EXPECT_THAT(site.Places("  hollow \t\n body "), ElementsAre("Class@1000", "Class@2000"));
        EXPECT_THAT(site.Places("hollow handstand"), IsEmpty());
        EXPECT_THAT(site.Places("the hollow"), ElementsAre("Class@1000"));
        EXPECT_THAT(site.Places("don't"), ElementsAre("Class@3000"));
        EXPECT_THAT(site.Places("foot-to-hand"), ElementsAre("Class@3000"));
        EXPECT_THAT(site.Places("hollow - body"), ElementsAre("Class@1000", "Class@2000"));
        EXPECT_THAT(site.Places("Vṛkṣāsana"), ElementsAre("Class@4000"));

        const TranscriptMatches found = site.Find("tree");
        ASSERT_EQ(found.matches.size(), 1u);
        EXPECT_EQ(found.matches[0].language, "en");
        EXPECT_EQ(found.matches[0].line.endMs, 4900);
        EXPECT_EQ(found.matches[0].line.words, "Then Vṛkṣāsana, the tree.");
    });
}

// Postgres splits a word at its apostrophe, and a line may have a word that begins
// with each half.
TEST(VideoTranscriptSearchTest, AWordWithAnApostropheIsFoundOnlyWhereItWasSaid) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchApostrophe", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        site.Add("Class", { "You're done, take a rest", "Don, take a rest",
            "Heels down, she'll spot you" });
        for (const char* typed : { "don't", "don\u2019t", "\"don't\"", "we're", "he'll" }) {
            EXPECT_THAT(site.Places(typed), IsEmpty()) << typed;
            EXPECT_EQ(site.Find(typed).total, 0) << typed;
        }
        EXPECT_THAT(site.NothingFoundFor(), ::testing::Contains("don't:2"));

        site.Add("Other", { "I said \u201cDon\u2019t\u201d.", "(don't) stop", "L'\u00e9quipe" });
        for (const char* typed : { "don't", "DON'T", "don\u2019t", "\u201cdon\u2019t\u201d", "don't," }) {
            EXPECT_THAT(site.Places(typed), ElementsAre("Other@0", "Other@1000")) << typed;
        }
        EXPECT_THAT(site.Places("don't stop"), ElementsAre("Other@1000"));
        EXPECT_THAT(site.Places("l'\u00e9qui"), ElementsAre("Other@2000"));  // its beginning
        EXPECT_THAT(site.Places("\u00e9quipe"), ElementsAre("Other@2000"));
        EXPECT_THAT(site.Places("she'll"), ElementsAre("Class@2000"));
    });
}

// Postgres reads "hip/shoulder" as the path of a file: one word.
TEST(VideoTranscriptSearchTest, WordsJoinedByASlashAreFoundOneAtATime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchSlash", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        site.Add("Class", { "Open the hip/shoulder", "Wrist and ankle", "Knees/toes/heels" });
        for (const char* typed : { "hip", "shoulder", "shoulders", "hip/shoulder",
                 "shoulder/hip", "/hip/" }) {
            EXPECT_THAT(site.Places(typed), ElementsAre("Class@0")) << typed;
        }
        EXPECT_THAT(site.Places("wrist/ankle"), ElementsAre("Class@1000"));
        EXPECT_THAT(site.Places("toe"), ElementsAre("Class@2000"));
        EXPECT_THAT(site.NothingFoundFor(), IsEmpty());
        EXPECT_THAT(site.Places("hip/ankle"), IsEmpty());
    });
}

// What a search means to Postgres is never what somebody typed.
TEST(VideoTranscriptSearchTest, TypedOperatorsAreOnlyCharacters) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchOperators", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        site.Add("Class", { "Rest now", "Hollow body" });
        for (const char* typed : { "!rest", "rest & now", "rest:*", "'rest'", "rest\\", "(rest",
                 "rest)", "\"rest now\"", "<-> rest" }) {
            EXPECT_THAT(site.Places(typed), ElementsAre("Class@0")) << typed;
        }
        for (const char* typed : { "rest | hollow", "' || 'x", "x'; DROP TABLE videos; --",
                 "\\", "%", "🤸" }) {
            EXPECT_THAT(site.Places(typed), IsEmpty()) << typed;
        }
    });
}

TEST(VideoTranscriptSearchTest, OnlyVideosTheViewerMayBeShown) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchAccess", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "gold_pass");
        site.Add("Public", { "Secret words" });
        site.Add("Members", { "Secret words" }, "signed_in");
        const int64_t pass = site.Add("Pass", { "Secret words" }, "permission");
        VideoTest::LimitToPermission(transaction, testDb, pass, gold);
        site.Add("Private", { "Secret words" }, "private");
        site.Add("Link", { "Secret words" }, "link");
        site.Add("Draft", { "Secret words" }, "public", "draft");
        site.Add("Archived", { "Secret words" }, "public", "archived");
        const int64_t member = VideoTest::AddPerson(transaction, testDb, "search-member@example.com");

        const auto expectFound = [&](const VideosFilter& viewer, std::vector<std::string> titles) {
            const TranscriptMatches found = site.Find("secret", viewer);
            std::vector<std::string> given;
            for (const TranscriptMatch& match : found.matches) {
                given.push_back(match.video.title);
            }
            EXPECT_THAT(given, ::testing::UnorderedElementsAreArray(titles));
            // The total gives a hidden video away no more than the lines do.
            EXPECT_EQ(found.total, static_cast<int64_t>(titles.size()));
        };
        expectFound(Visitor(), { "Public" });
        expectFound(VideosFilter::ForViewer(member, false, {}), { "Public", "Members" });
        expectFound(VideosFilter::ForViewer(member, false, { gold + 1 }), { "Public", "Members" });
        expectFound(VideosFilter::ForViewer(member, false, { gold }), { "Public", "Members", "Pass" });
        expectFound(VideosFilter::ForViewer(site.owner, false, {}),
            { "Public", "Members", "Pass", "Private" });
        expectFound(VideosFilter::ForViewer(member, true, {}),
            { "Public", "Members", "Pass", "Private" });
    });
}

TEST(VideoTranscriptSearchTest, EachVideosFirstLineComesBeforeAnysSecond) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchOrder", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        VideoTest::SetAddedAt(transaction, site.Add("Old", { "Rest", "Rest", "Rest" }),
            "2026-01-01 12:00:00+00");
        VideoTest::SetAddedAt(transaction, site.Add("New", { "Hello", "Rest", "Rest" }),
            "2026-02-01 12:00:00+00");
        EXPECT_THAT(site.Places("rest"),
            ElementsAre("New@1000", "Old@0", "New@2000", "Old@1000", "Old@2000"));

        site.settings.transcriptSearchMaxResults = 3;
        EXPECT_THAT(site.Places("rest"), ElementsAre("New@1000", "Old@0", "New@2000"));
        EXPECT_EQ(site.Find("rest").total, 5);
        // A setting that makes no sense is held to one that does.
        site.settings.transcriptSearchMaxResults = 0;
        EXPECT_THAT(site.Places("rest"), ElementsAre("New@1000"));
    });
}

TEST(VideoTranscriptSearchTest, WhatCannotBeLookedForIsRefusedAndNotCounted) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptSearchRefused", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        site.settings.transcriptSearchMaxLength = 10;
        for (const std::string& typed : std::vector<std::string>{
                 "", "   ", "?!", "- -", std::string(11, 'a'), "a\x01" "b", "\xff" }) {
            EXPECT_EQ(site.Find(typed).problem.field, "q") << typed;
            EXPECT_FALSE(site.Find(typed).problem.Ok()) << typed;
        }
        // Characters, not bytes, and not the spaces around them.
        EXPECT_TRUE(site.Find(" ṛṛṛṛṛṛṛṛṛṛ ").problem.Ok());
        EXPECT_THAT(site.NothingFoundFor(), ElementsAre("ṛṛṛṛṛṛṛṛṛṛ:1"));

        // The longest search any setting allows still fits the totals' index.
        site.settings.transcriptSearchMaxLength = 1000000;
        std::string longest;
        for (int i = 0; i < 500; ++i) {
            longest += "🤸";
        }
        EXPECT_TRUE(site.Find(longest).problem.Ok());
        EXPECT_FALSE(site.Find(longest + "a").problem.Ok());
    });
}

TEST(VideoSearchTotalsTest, OnlyASearchThatFindsNothingIsCounted) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsNothing", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        site.Add("Class", { "Handstand" });
        site.Find("handstand");
        site.Find("Sore  wrists");
        site.Find("sore wrists");
        site.Find("splits");
        EXPECT_THAT(site.NothingFoundFor(), ElementsAre("sore wrists:2", "splits:1"));
    });
}

TEST(VideoSearchTotalsTest, OldOnesAreClearedAsTotalsAreWrittenAndRead) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsCleared", [&](Transaction& transaction) {
        Site site{ transaction, testDb };
        const auto addOld = [&] {
            transaction.RunSqlStatement(
                "INSERT INTO video_search_totals (day, words, search_count) VALUES "
                "((now() AT TIME ZONE 'UTC')::date - 30, 'old', 9), "
                "((now() AT TIME ZONE 'UTC')::date - 29, 'recent', 2)");
        };
        const auto count = [&] {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM video_search_totals");
        };
        // 90 days without a setting.
        addOld();
        EXPECT_THAT(site.NothingFoundFor(), ElementsAre("old:9", "recent:2"));
        site.settings.searchTotalsKeepDays = 30;
        EXPECT_THAT(site.NothingFoundFor(), ElementsAre("recent:2"));
        EXPECT_EQ(count(), "1");

        transaction.RunSqlStatement("DELETE FROM video_search_totals");
        addOld();
        site.Find("splits");
        EXPECT_EQ(count(), "2");
        EXPECT_THAT(site.NothingFoundFor(), ElementsAre("recent:2", "splits:1"));
    });
}

}  // namespace
}  // namespace Video
