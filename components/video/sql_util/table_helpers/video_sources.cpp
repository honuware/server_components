#include "sql_util/table_helpers/video_sources.h"

#include <stdexcept>
#include <string>

#include "db_schema/video_sources.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

VideoSources::VideoSources(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t VideoSources::AddSource(Transaction& transaction, const KeyValueTable& source) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kVideoSourcesTable, source);
}

KeyValueTable VideoSources::GetSource(Transaction& transaction, int64_t sourceId) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kVideoSourcesTable,
        DbSchema::kVideoSourcesId, StringFromInt(sourceId));
}

KeyValueTable VideoSources::GetPrimary(Transaction& transaction, int64_t videoId) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, video_id, provider, external_ref, mime_type, is_primary, created_at "
        "FROM video_sources WHERE video_id = $1::bigint AND is_primary",
        StringFromInt(videoId));
    return rows.empty() ? KeyValueTable() : rows[0];
}

KeyValueTableArray VideoSources::ListForVideo(Transaction& transaction, int64_t videoId) const {
    return DbCrud::GetRowsByValuesWithOrderBy(
        transaction, databaseHelper_, DbSchema::kVideoSourcesTable,
        { { std::string(DbSchema::kVideoSourcesVideoId), StringFromInt(videoId) } },
        DbSchema::kVideoSourcesId, /*asc=*/true);
}

KeyValueTableArray VideoSources::ListPrimaries(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, video_id, provider, external_ref, mime_type, is_primary, created_at "
        "FROM video_sources WHERE is_primary");
}

bool VideoSources::UpdateSource(
    Transaction& transaction, int64_t sourceId, const KeyValueTable& changes) {
    for (const auto& [column, value] : changes) {
        if (column != DbSchema::kVideoSourcesProvider
            && column != DbSchema::kVideoSourcesExternalRef
            && column != DbSchema::kVideoSourcesMimeType) {
            throw std::invalid_argument("VideoSources::UpdateSource - " + column + " can't be set");
        }
    }
    if (GetSource(transaction, sourceId).empty()) {
        return false;
    }
    if (!changes.empty()) {
        DbCrud::UpdateRow(
            transaction, databaseHelper_, DbSchema::kVideoSourcesTable,
            DbSchema::kVideoSourcesId, StringFromInt(sourceId), changes);
    }
    return true;
}

bool VideoSources::SetPrimary(Transaction& transaction, int64_t videoId, int64_t sourceId) {
    const std::string video = StringFromInt(videoId);
    const std::string source = StringFromInt(sourceId);
    transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM videos WHERE id = $1::bigint FOR UPDATE", video);
    if (transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT id FROM video_sources WHERE id = $1::bigint AND video_id = $2::bigint",
            source, video).empty()) {
        return false;
    }
    // Two statements, in this order: a unique index is checked row by row, so a
    // single UPDATE could meet two primaries on its way.
    transaction.RunSqlStatement(
        "UPDATE video_sources SET is_primary = FALSE "
        "WHERE video_id = $1::bigint AND is_primary AND id <> $2::bigint", video, source);
    transaction.RunSqlStatement(
        "UPDATE video_sources SET is_primary = TRUE WHERE id = $1::bigint", source);
    return true;
}

bool VideoSources::DeleteSource(Transaction& transaction, int64_t sourceId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_sources WHERE id = $1::bigint RETURNING id",
        StringFromInt(sourceId)).empty();
}

}  // namespace TableHelpers
