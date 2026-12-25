#include "sql_util/table_helpers/video_search_totals.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using ::testing::UnorderedElementsAre;

std::vector<std::string> MostSearched(
    Transaction& transaction, const VideoSearchTotals& totals, int64_t limit = 100) {
    std::vector<std::string> found;
    for (const KeyValueTable& row : totals.ListMostSearched(transaction, limit)) {
        found.push_back(row.at("words") + ":" + row.at("search_count"));
    }
    return found;
}

void AddDaysAgo(
    Transaction& transaction, const std::string& words, int daysAgo, int count) {
    transaction.RunSqlStatement(
        "INSERT INTO video_search_totals (day, words, search_count) "
        "VALUES ((now() AT TIME ZONE 'UTC')::date - $1::int, $2, $3::bigint)",
        std::to_string(daysAgo), words, std::to_string(count));
}

TEST(VideoSearchTotalsTest, CountsByWordsAndDay) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsCount", [&](Transaction& transaction) {
        VideoSearchTotals totals(testDb.GetDatabaseHelper());
        totals.AddSearch(transaction, "Sore wrists", "UTC");
        totals.AddSearch(transaction, "  sore \t WRISTS ", "UTC");
        totals.AddSearch(transaction, "splits", "UTC");
        AddDaysAgo(transaction, "splits", 3, 4);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_search_totals"), "3");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT search_count FROM video_search_totals WHERE words = 'sore wrists' "
            "AND day = (now() AT TIME ZONE 'UTC')::date"), "2");
        EXPECT_THAT(MostSearched(transaction, totals), ElementsAre("splits:5", "sore wrists:2"));

        int64_t total = 0;
        const KeyValueTableArray first = totals.ListMostSearched(transaction, 1, &total);
        ASSERT_EQ(first.size(), 1u);
        EXPECT_EQ(total, 2);
        EXPECT_EQ(first[0].at("last_day"), transaction.RunSqlStatementReturningOneValue(
            "SELECT (now() AT TIME ZONE 'UTC')::date"));
    });
}

// There is nowhere to put who searched.
TEST(VideoSearchTotalsTest, KeepsNothingButTheDayTheWordsAndTheCount) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsColumns", [&](Transaction& transaction) {
        std::vector<std::string> columns;
        for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
                 "SELECT column_name FROM information_schema.columns "
                 "WHERE table_schema = current_schema() AND table_name = 'video_search_totals'")) {
            columns.push_back(row.at("column_name"));
        }
        EXPECT_THAT(columns, UnorderedElementsAre("id", "day", "words", "search_count"));
    });
}

TEST(VideoSearchTotalsTest, TheDayIsTheGivenTimeZones) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsZone", [&](Transaction& transaction) {
        VideoSearchTotals totals(testDb.GetDatabaseHelper());
        // 26 hours apart, so never on the same day.
        totals.AddSearch(transaction, "wrists", "Pacific/Kiritimati");
        totals.AddSearch(transaction, "wrists", "Etc/GMT+12");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(DISTINCT day) FROM video_search_totals"), "2");
    });
}

TEST(VideoSearchTotalsTest, ADayHasRoomForSoManyDifferentSearches) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsRoom", [&](Transaction& transaction) {
        VideoSearchTotals totals(testDb.GetDatabaseHelper());
        AddDaysAgo(transaction, "yesterday", 1, 1);
        for (const char* words : { "a", "b", "c", "a" }) {
            totals.AddSearch(transaction, words, "UTC", 2);
        }
        EXPECT_THAT(MostSearched(transaction, totals), ElementsAre("a:2", "b:1", "yesterday:1"));
    });
}

TEST(VideoSearchTotalsTest, DeletesTheDaysNoLongerKept) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsOld", [&](Transaction& transaction) {
        VideoSearchTotals totals(testDb.GetDatabaseHelper());
        AddDaysAgo(transaction, "today", 0, 1);
        AddDaysAgo(transaction, "last kept", 6, 2);
        AddDaysAgo(transaction, "too old", 7, 3);
        EXPECT_EQ(totals.DeleteOlderThan(transaction, 7, "UTC"), 1);
        EXPECT_THAT(MostSearched(transaction, totals), ElementsAre("last kept:2", "today:1"));
        EXPECT_EQ(totals.DeleteOlderThan(transaction, 7, "UTC"), 0);
        EXPECT_EQ(totals.DeleteOlderThan(transaction, 1, "UTC"), 1);
        EXPECT_THAT(MostSearched(transaction, totals), ElementsAre("today:1"));
    });
}

}  // namespace
}  // namespace TableHelpers
