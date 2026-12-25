#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/video/video_key_value_table.h"
#include "business_logic/video/video_library_query.h"
#include "business_logic/video/video_library_settings.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/video_transcripts.h"
#include "sql_util/table_helpers/videos.h"

namespace Video {

struct TranscriptMatch {
    VideoRecord video;
    std::string language;
    TableHelpers::VideoTranscriptLine line;
};

struct TranscriptMatches {
    LibraryProblem problem;
    std::vector<TranscriptMatch> matches;
    // How many lines there are altogether, those past the limit included.
    int64_t total = 0;
};

struct SearchTotal {
    std::string words;
    int64_t count = 0;
    std::string lastDay;  // "2026-12-24", in the site's time zone
};

struct SearchTotals {
    std::vector<SearchTotal> items;
    int64_t total = 0;  // different searches, those past the limit included
    int64_t keptDays = 0;
};

// Finds what was said, across the videos.
class TranscriptSearch {
public:
    static constexpr int64_t kMaxTotals = 200;

    // The settings' limits, kept inside what the database and a page can bear.
    TranscriptSearch(DatabaseHelper databaseHelper, VideoLibrarySettings settings);

    // The lines that have every word of `text`, in any order and whatever their
    // capitals. A word is found by its beginning ("hand" finds "handstand") and
    // by its English stem ("handstands" does too). One with an apostrophe has no
    // stem: "don't" finds only the words that begin with "don't".
    //
    // Only from the videos the viewer may be shown, by
    // TableHelpers::VideoViewerCondition in the same query: the rule every list of
    // videos goes by, so a `link` video's words are found by nobody, and neither
    // the lines nor `total` says that a hidden video has the words.
    //
    // Each video's first such line comes first, newest video first, then each
    // one's second: a class that says a word fifty times doesn't hide the others.
    //
    // A search that finds nothing is counted by its words and the day, with
    // nothing about who searched.
    TranscriptMatches Find(
        Transaction& transaction, const TableHelpers::VideosFilter& viewer,
        std::string_view text);

    // The searches that found nothing, most frequent first. For people who manage
    // videos: the route asks.
    SearchTotals FoundNothing(Transaction& transaction);

private:
    // Clearing is done as the totals are written and read, so it needs no job that
    // an app could forget to schedule, and nobody is shown an old one.
    void ClearOldTotals(Transaction& transaction);

    DatabaseHelper databaseHelper_;
    VideoLibrarySettings settings_;
};

}  // namespace Video
