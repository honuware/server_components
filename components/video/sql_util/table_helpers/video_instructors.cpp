#include "sql_util/table_helpers/video_instructors.h"

#include <string>

#include "sql_util/table_helpers/videos.h"
#include "util/types.h"

namespace TableHelpers {

VideoInstructors::VideoInstructors(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

void VideoInstructors::Replace(
    Transaction& transaction, int64_t videoId, const std::vector<int64_t>& personIds) {
    transaction.RunSqlStatement(
        "DELETE FROM video_instructors WHERE video_id = $1::bigint", StringFromInt(videoId));
    transaction.RunSqlStatement(
        "INSERT INTO video_instructors (video_id, person_id, sort_order) "
        "SELECT $1::bigint, o.person_id, min(o.place) "
        "FROM unnest($2::bigint[]) WITH ORDINALITY AS o (person_id, place) GROUP BY o.person_id",
        StringFromInt(videoId), BigintArrayText(personIds));
}

std::vector<int64_t> VideoInstructors::ListPersonIds(
    Transaction& transaction, int64_t videoId) const {
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT person_id FROM video_instructors WHERE video_id = $1::bigint "
             "ORDER BY sort_order, id",
             StringFromInt(videoId))) {
        ids.push_back(std::stoll(row.at("person_id")));
    }
    return ids;
}

KeyValueTableArray VideoInstructors::ListForVideos(
    Transaction& transaction, const std::vector<int64_t>& videoIds) const {
    if (videoIds.empty()) {
        return {};
    }
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT i.video_id, i.person_id, btrim(p.first_name || ' ' || p.last_name) AS name "
        "FROM video_instructors i JOIN people p ON p.id = i.person_id "
        "WHERE i.video_id = ANY($1::bigint[]) ORDER BY i.video_id, i.sort_order, i.id",
        BigintArrayText(videoIds));
}

bool VideoInstructors::IsInstructor(
    Transaction& transaction, int64_t videoId, int64_t personId) const {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_instructors WHERE video_id = $1::bigint AND person_id = $2::bigint",
        StringFromInt(videoId), StringFromInt(personId)).empty();
}

bool VideoInstructors::TeachesAny(Transaction& transaction, int64_t personId) const {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_instructors WHERE person_id = $1::bigint LIMIT 1",
        StringFromInt(personId)).empty();
}

bool VideoInstructors::TeachesVideoWithTag(
    Transaction& transaction, int64_t personId, int64_t tagId) const {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT i.id FROM video_instructors i "
        "JOIN video_tag_assignments a ON a.video_id = i.video_id "
        "WHERE i.person_id = $1::bigint AND a.tag_id = $2::bigint LIMIT 1",
        StringFromInt(personId), StringFromInt(tagId)).empty();
}

}  // namespace TableHelpers
