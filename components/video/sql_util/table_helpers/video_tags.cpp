#include "sql_util/table_helpers/video_tags.h"

#include <string>

#include "sql_util/table_helpers/videos.h"
#include "util/types.h"

namespace TableHelpers {

VideoTags::VideoTags(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t VideoTags::FindOrCreate(Transaction& transaction, std::string_view name) {
    // The no-op update is what makes RETURNING answer for a tag that's there.
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO video_tags (name) VALUES ($1) "
        "ON CONFLICT (name) DO UPDATE SET name = video_tags.name RETURNING id",
        std::string(name)));
}

int64_t VideoTags::FindByName(Transaction& transaction, std::string_view name) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_tags WHERE name = $1::citext", std::string(name));
    return rows.empty() ? 0 : std::stoll(rows[0].at("id"));
}

KeyValueTable VideoTags::GetTag(Transaction& transaction, int64_t tagId) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, name::text AS name FROM video_tags WHERE id = $1::bigint",
        StringFromInt(tagId));
    return rows.empty() ? KeyValueTable() : rows[0];
}

KeyValueTableArray VideoTags::ListAll(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT t.id, t.name::text AS name, count(a.id) AS video_count, "
        "COALESCE(bool_or(a.position IS NOT NULL), FALSE) AS ordered "
        "FROM video_tags t LEFT JOIN video_tag_assignments a ON a.tag_id = t.id "
        "GROUP BY t.id, t.name ORDER BY t.name, t.id");
}

KeyValueTableArray VideoTags::ListForInstructor(
    Transaction& transaction, const VideosFilter& viewer, int64_t personId) const {
    ExecParamsHelper params;
    const std::string person = params.AddParam(StringFromInt(personId));
    const std::string access = VideoViewerCondition(viewer, params);
    return transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
        "SELECT t.id, t.name::text AS name, count(a.id) AS video_count, "
        "COALESCE(bool_or(a.position IS NOT NULL), FALSE) AS ordered "
        "FROM video_tags t JOIN video_tag_assignments a ON a.tag_id = t.id "
        "JOIN videos v ON v.id = a.video_id WHERE "
            "(" + access + " OR EXISTS (SELECT 1 FROM video_instructors i "
            "WHERE i.video_id = v.id AND i.person_id = " + person + "::bigint))"
            " GROUP BY t.id, t.name ORDER BY t.name, t.id",
        params);
}

std::vector<int64_t> VideoTags::VideoIdsShownTo(
    Transaction& transaction, int64_t tagId, const VideosFilter& viewer, int64_t personId) const {
    ExecParamsHelper params;
    const std::string tag = params.AddParam(StringFromInt(tagId));
    const std::string person = params.AddParam(StringFromInt(personId));
    const std::string access = VideoViewerCondition(viewer, params);
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
             "SELECT a.video_id FROM video_tag_assignments a JOIN videos v ON v.id = a.video_id "
             "WHERE a.tag_id = " + tag + "::bigint AND (" + access
                 + " OR EXISTS (SELECT 1 FROM video_instructors i "
                 "WHERE i.video_id = v.id AND i.person_id = " + person + "::bigint)) "
                 "ORDER BY a.video_id",
             params)) {
        ids.push_back(std::stoll(row.at("video_id")));
    }
    return ids;
}

bool VideoTags::RenameTag(Transaction& transaction, int64_t tagId, std::string_view name) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE video_tags SET name = $2 WHERE id = $1::bigint RETURNING id",
        StringFromInt(tagId), std::string(name)).empty();
}

bool VideoTags::DeleteTag(Transaction& transaction, int64_t tagId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_tags WHERE id = $1::bigint RETURNING id", StringFromInt(tagId)).empty();
}

void VideoTags::Merge(Transaction& transaction, int64_t fromTagId, int64_t intoTagId) {
    transaction.RunSqlStatement(
        "INSERT INTO video_tag_assignments (video_id, tag_id) "
        "SELECT a.video_id, $2::bigint FROM video_tag_assignments a WHERE a.tag_id = $1::bigint "
        "ON CONFLICT (video_id, tag_id) DO NOTHING",
        StringFromInt(fromTagId), StringFromInt(intoTagId));
    DeleteTag(transaction, fromTagId);
}

void VideoTags::ReplaceForVideo(
    Transaction& transaction, int64_t videoId, const std::vector<int64_t>& tagIds) {
    const std::string ids = BigintArrayText(tagIds);
    transaction.RunSqlStatement(
        "DELETE FROM video_tag_assignments "
        "WHERE video_id = $1::bigint AND NOT (tag_id = ANY($2::bigint[]))",
        StringFromInt(videoId), ids);
    transaction.RunSqlStatement(
        "INSERT INTO video_tag_assignments (video_id, tag_id) "
        "SELECT DISTINCT $1::bigint, t.id FROM unnest($2::bigint[]) AS t (id) "
        "ON CONFLICT (video_id, tag_id) DO NOTHING",
        StringFromInt(videoId), ids);
}

KeyValueTableArray VideoTags::ListForVideos(
    Transaction& transaction, const std::vector<int64_t>& videoIds) const {
    if (videoIds.empty()) {
        return {};
    }
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT a.video_id, a.tag_id, t.name::text AS name, a.position "
        "FROM video_tag_assignments a JOIN video_tags t ON t.id = a.tag_id "
        "WHERE a.video_id = ANY($1::bigint[]) ORDER BY a.video_id, t.name, t.id",
        BigintArrayText(videoIds));
}

KeyValueTableArray VideoTags::ListVideosOfTag(Transaction& transaction, int64_t tagId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT a.video_id, v.title, v.status, a.position "
        "FROM video_tag_assignments a JOIN videos v ON v.id = a.video_id "
        "WHERE a.tag_id = $1::bigint "
        "ORDER BY a.position NULLS LAST, COALESCE(v.added_at, v.created_at) DESC, v.id DESC",
        StringFromInt(tagId));
}

void VideoTags::SaveOrder(
    Transaction& transaction, int64_t tagId, const std::vector<int64_t>& videoIds) {
    transaction.RunSqlStatement(
        "UPDATE video_tag_assignments SET position = NULL WHERE tag_id = $1::bigint",
        StringFromInt(tagId));
    transaction.RunSqlStatement(
        "UPDATE video_tag_assignments a SET position = o.place "
        "FROM unnest($2::bigint[]) WITH ORDINALITY AS o (video_id, place) "
        "WHERE a.tag_id = $1::bigint AND a.video_id = o.video_id",
        StringFromInt(tagId), BigintArrayText(videoIds));
}

bool VideoTags::LockTag(Transaction& transaction, int64_t tagId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_tags WHERE id = $1::bigint FOR UPDATE", StringFromInt(tagId)).empty();
}

}  // namespace TableHelpers
