#include "sql_util/table_helpers/video_watches.h"

#include <string>

#include "sql_util/table_helpers/videos.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr const char* kColumns = "person_id, video_id, position_ms, last_watched_at, finished_at";

}  // namespace

VideoWatches::VideoWatches(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

void VideoWatches::SaveProgress(
    Transaction& transaction, int64_t personId, int64_t videoId, int64_t positionMs,
    bool finishes) {
    transaction.RunSqlStatement(
        "INSERT INTO video_watches (person_id, video_id, position_ms, finished_at) "
        "VALUES ($1::bigint, $2::bigint, $3::bigint, CASE WHEN $4::boolean THEN now_us() END) "
        "ON CONFLICT (person_id, video_id) DO UPDATE SET position_ms = EXCLUDED.position_ms, "
        "last_watched_at = now_us(), "
        "finished_at = COALESCE(video_watches.finished_at, EXCLUDED.finished_at)",
        StringFromInt(personId), StringFromInt(videoId), StringFromInt(positionMs),
        finishes ? "true" : "false");
}

void VideoWatches::SetFinished(
    Transaction& transaction, int64_t personId, int64_t videoId, bool finished) {
    transaction.RunSqlStatement(
        "INSERT INTO video_watches (person_id, video_id, finished_at) "
        "VALUES ($1::bigint, $2::bigint, CASE WHEN $3::boolean THEN now_us() END) "
        "ON CONFLICT (person_id, video_id) DO UPDATE SET finished_at = CASE "
        "WHEN $3::boolean THEN COALESCE(video_watches.finished_at, EXCLUDED.finished_at) END",
        StringFromInt(personId), StringFromInt(videoId), finished ? "true" : "false");
}

KeyValueTable VideoWatches::GetWatch(
    Transaction& transaction, int64_t personId, int64_t videoId) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT " + std::string(kColumns) + " FROM video_watches "
        "WHERE person_id = $1::bigint AND video_id = $2::bigint",
        StringFromInt(personId), StringFromInt(videoId));
    return rows.empty() ? KeyValueTable() : rows[0];
}

KeyValueTableArray VideoWatches::ListForVideos(
    Transaction& transaction, int64_t personId, const std::vector<int64_t>& videoIds) const {
    if (videoIds.empty()) {
        return {};
    }
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT " + std::string(kColumns) + " FROM video_watches "
        "WHERE person_id = $1::bigint AND video_id = ANY($2::bigint[])",
        StringFromInt(personId), BigintArrayText(videoIds));
}

}  // namespace TableHelpers
