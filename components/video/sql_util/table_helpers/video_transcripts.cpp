#include "sql_util/table_helpers/video_transcripts.h"

#include <utility>

#include "util/json_value.h"
#include "util/types.h"

namespace TableHelpers {

VideoTranscripts::VideoTranscripts(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

void VideoTranscripts::ReplaceForVideo(
    Transaction& transaction, int64_t videoId, std::string_view language,
    const std::vector<VideoTranscriptLine>& lines) {
    DeleteForVideo(transaction, videoId);
    if (lines.empty()) {
        return;
    }
    // An hour of class is over a thousand lines, so they go as one JSON
    // parameter rather than a statement each.
    Json::JsonArray rows;
    for (const VideoTranscriptLine& line : lines) {
        rows.push_back(Json::Value(Json::JsonObject{
            { "start_ms", Json::Value(line.startMs) },
            { "end_ms", Json::Value(line.endMs) },
            { "words", Json::Value(line.words) },
        }));
    }
    transaction.RunSqlStatement(
        "INSERT INTO video_transcript_lines (video_id, language, start_ms, end_ms, words) "
        "SELECT $1::bigint, $2::text, (given.line->>'start_ms')::bigint, "
        "(given.line->>'end_ms')::bigint, given.line->>'words' "
        "FROM jsonb_array_elements($3::jsonb) WITH ORDINALITY AS given(line, place) "
        "ORDER BY given.place",
        StringFromInt(videoId), std::string(language),
        Json::Value(std::move(rows)).ToString());
}

KeyValueTableArray VideoTranscripts::ListForVideo(
    Transaction& transaction, int64_t videoId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT language, start_ms, end_ms, words FROM video_transcript_lines "
        "WHERE video_id = $1::bigint ORDER BY start_ms, id",
        StringFromInt(videoId));
}

void VideoTranscripts::DeleteForVideo(Transaction& transaction, int64_t videoId) {
    transaction.RunSqlStatement(
        "DELETE FROM video_transcript_lines WHERE video_id = $1::bigint",
        StringFromInt(videoId));
}

}  // namespace TableHelpers
