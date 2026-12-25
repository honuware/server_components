#include "sql_util/table_helpers/video_search_totals.h"

#include "util/types.h"

namespace TableHelpers {

VideoSearchTotals::VideoSearchTotals(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

void VideoSearchTotals::AddSearch(
    Transaction& transaction, std::string_view words, std::string_view timeZone,
    int64_t maxSearchesPerDay) {
    // The room is asked of a new search only: the conflict is one already there,
    // or one that somebody else added this moment.
    transaction.RunSqlStatement(
        "WITH search AS (SELECT (now() AT TIME ZONE $2::text)::date AS day, "
        "lower(btrim(regexp_replace($1::text, '\\s+', ' ', 'g'))) AS words) "
        "INSERT INTO video_search_totals AS t (day, words, search_count) "
        "SELECT s.day, s.words, 1 FROM search s "
        "WHERE EXISTS (SELECT 1 FROM video_search_totals h "
        "WHERE h.day = s.day AND h.words = s.words) "
        "OR (SELECT count(*) FROM video_search_totals h WHERE h.day = s.day) < $3::bigint "
        "ON CONFLICT (day, words) DO UPDATE SET search_count = t.search_count + 1",
        std::string(words), std::string(timeZone), StringFromInt(maxSearchesPerDay));
}

KeyValueTableArray VideoSearchTotals::ListMostSearched(
    Transaction& transaction, int64_t limit, int64_t* totalCount) const {
    if (totalCount != nullptr) {
        *totalCount = std::stoll(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(DISTINCT words) FROM video_search_totals"));
    }
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT words, sum(search_count)::bigint AS search_count, "
        "to_char(max(day), 'YYYY-MM-DD') AS last_day FROM video_search_totals "
        "GROUP BY words ORDER BY sum(search_count) DESC, max(day) DESC, words "
        "LIMIT $1::bigint",
        StringFromInt(limit));
}

int64_t VideoSearchTotals::DeleteOlderThan(
    Transaction& transaction, int64_t keepDays, std::string_view timeZone) {
    return static_cast<int64_t>(transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_search_totals "
        "WHERE day <= (now() AT TIME ZONE $2::text)::date - $1::int RETURNING id",
        StringFromInt(keepDays), std::string(timeZone)).size());
}

}  // namespace TableHelpers
