#include "sql_util/table_helpers/videos.h"

#include <stdexcept>
#include <string>
#include <utility>

#include "db_schema/videos.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kColumns =
    "v.id, v.title, v.description, v.owner_person_id, v.status, v.visibility, "
    "v.duration_ms, v.created_at, v.updated_at, v.category_id, v.added_at";

constexpr std::string_view kNewestFirst = " ORDER BY v.created_at DESC, v.id DESC";

// The WHERE clause for the filter; its values become parameters.
std::string WhereClause(const VideosFilter& filter, ExecParamsHelper& params) {
    return filter.everything ? std::string() : " WHERE " + VideoViewerCondition(filter, params);
}

}  // namespace

std::string BigintArrayText(const std::vector<int64_t>& values) {
    std::string array = "{";
    for (size_t i = 0; i < values.size(); ++i) {
        array += (i == 0 ? "" : ",") + StringFromInt(values[i]);
    }
    return array + "}";
}

std::string VideoViewerCondition(const VideosFilter& filter, ExecParamsHelper& params) {
    if (filter.everything) {
        return "(TRUE)";
    }
    std::string mayWatch = "v.visibility = 'public'";
    if (filter.viewerPersonId.has_value()) {
        mayWatch += " OR v.visibility = 'signed_in'";
        mayWatch += " OR v.owner_person_id = "
            + params.AddParam(StringFromInt(*filter.viewerPersonId)) + "::bigint";
    }
    if (filter.managesVideos) {
        mayWatch += " OR TRUE";
    }
    if (!filter.permissionIds.empty()) {
        mayWatch += " OR (v.visibility = 'permission' AND EXISTS (SELECT 1 "
            "FROM video_access_permissions a WHERE a.video_id = v.id AND a.permission_id = ANY("
            + params.AddParam(BigintArrayText(filter.permissionIds)) + "::bigint[])))";
    }
    return "(v.status = 'ready' AND v.visibility <> 'link' AND (" + mayWatch + "))";
}

std::string VideoWatchCondition(const VideosFilter& filter, ExecParamsHelper& params) {
    if (filter.everything || filter.managesVideos) {
        return "(TRUE)";
    }
    std::string listed = VideoViewerCondition(filter, params);
    if (!filter.viewerPersonId.has_value()) {
        return listed;
    }
    return "(" + listed + " OR v.owner_person_id = "
        + params.AddParam(StringFromInt(*filter.viewerPersonId)) + "::bigint)";
}

VideosFilter VideosFilter::Everything() {
    VideosFilter filter;
    filter.everything = true;
    return filter;
}

VideosFilter VideosFilter::ForViewer(
    std::optional<int64_t> viewerPersonId,
    bool managesVideos,
    std::vector<int64_t> permissionIds) {
    VideosFilter filter;
    filter.viewerPersonId = viewerPersonId;
    filter.managesVideos = managesVideos;
    filter.permissionIds = std::move(permissionIds);
    return filter;
}

Videos::Videos(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t Videos::AddVideo(Transaction& transaction, const KeyValueTable& video) {
    KeyValueTable row = video;
    // A column left out is null; an empty string is not a number.
    for (std::string_view nullable : {
             DbSchema::kVideosDurationMs, DbSchema::kVideosCategoryId, DbSchema::kVideosAddedAt }) {
        const auto found = row.find(std::string(nullable));
        if (found != row.end() && found->second.empty()) {
            row.erase(found);
        }
    }
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kVideosTable, row);
}

KeyValueTable Videos::GetVideo(Transaction& transaction, int64_t videoId) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kVideosTable,
        DbSchema::kVideosId, StringFromInt(videoId));
}

bool Videos::UpdateVideo(
    Transaction& transaction, int64_t videoId, const KeyValueTable& changes) {
    for (std::string_view column : {
             DbSchema::kVideosId, DbSchema::kVideosCreatedAt, DbSchema::kVideosUpdatedAt }) {
        if (changes.count(std::string(column)) != 0) {
            throw std::invalid_argument(
                "Videos::UpdateVideo - " + std::string(column) + " can't be set");
        }
    }
    if (GetVideo(transaction, videoId).empty()) {
        return false;
    }
    KeyValueTable row = changes;
    // Column names from the schema's own constants, never the caller's.
    for (std::string_view nullable : {
             DbSchema::kVideosDurationMs, DbSchema::kVideosCategoryId, DbSchema::kVideosAddedAt }) {
        const auto found = row.find(std::string(nullable));
        if (found != row.end() && found->second.empty()) {
            row.erase(found);
            transaction.RunSqlStatement(
                "UPDATE videos SET " + std::string(nullable) + " = NULL WHERE id = $1::bigint",
                StringFromInt(videoId));
        }
    }
    // The time is read first and passed as a value. DbCrud's way of writing
    // now_us() (allowedSqlKeywords) looks at every column's value, so a video
    // titled "now_us()" would be run as SQL.
    row[std::string(DbSchema::kVideosUpdatedAt)] =
        transaction.RunSqlStatementReturningOneValue("SELECT now_us()");
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kVideosTable,
        DbSchema::kVideosId, StringFromInt(videoId), row);
    return true;
}

bool Videos::DeleteVideo(Transaction& transaction, int64_t videoId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM videos WHERE id = $1::bigint RETURNING id",
        StringFromInt(videoId)).empty();
}

KeyValueTableArray Videos::ListPage(
    Transaction& transaction,
    const VideosFilter& filter,
    int64_t page,
    int64_t pageSize,
    int64_t* totalCount) const {
    if (page < 1 || pageSize < 1) {
        throw std::invalid_argument("Videos::ListPage - page and pageSize start at 1");
    }
    if (totalCount != nullptr) {
        ExecParamsHelper countParams;
        const std::string where = WhereClause(filter, countParams);
        *totalCount = std::stoll(transaction.RunSqlStatementReturningOneValueHelper(
            "SELECT count(*) FROM videos v" + where, countParams));
    }
    ExecParamsHelper params;
    std::string sql = "SELECT " + std::string(kColumns) + " FROM videos v"
        + WhereClause(filter, params) + std::string(kNewestFirst);
    sql += " LIMIT " + params.AddParam(StringFromInt(pageSize)) + "::bigint";
    sql += " OFFSET (" + params.AddParam(StringFromInt(page)) + "::bigint - 1) * "
        + params.AddParam(StringFromInt(pageSize)) + "::bigint";
    return transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params);
}

KeyValueTableArray Videos::ListAll(
    Transaction& transaction, const VideosFilter& filter) const {
    ExecParamsHelper params;
    const std::string where = WhereClause(filter, params);
    return transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
        "SELECT " + std::string(kColumns) + " FROM videos v" + where + std::string(kNewestFirst),
        params);
}

}  // namespace TableHelpers
