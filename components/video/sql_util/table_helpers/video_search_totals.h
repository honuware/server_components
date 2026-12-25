#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `video_search_totals` (db_schema/video_transcripts.h): how often a
// search found nothing. Nothing here takes, or may take, who searched.
//
// `timeZone` is an IANA name; the days are that zone's.
class VideoSearchTotals {
public:
    // A search is open to anyone, so a day keeps this many different searches
    // and no more. One it already has goes on being counted.
    static constexpr int64_t kMaxSearchesPerDay = 1000;

    explicit VideoSearchTotals(DatabaseHelper databaseHelper);

    // One more search today for these words, whatever their capitals and spacing.
    void AddSearch(
        Transaction& transaction, std::string_view words, std::string_view timeZone,
        int64_t maxSearchesPerDay = kMaxSearchesPerDay);

    // words, search_count (over all the days kept) and last_day ("2026-12-24"),
    // the most searched first and then the latest. `totalCount`, when given, gets
    // how many different searches there are altogether.
    KeyValueTableArray ListMostSearched(
        Transaction& transaction, int64_t limit, int64_t* totalCount = nullptr) const;

    // Keeps today and the days before it, `keepDays` in all, and returns how many
    // rows went.
    int64_t DeleteOlderThan(
        Transaction& transaction, int64_t keepDays, std::string_view timeZone);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
