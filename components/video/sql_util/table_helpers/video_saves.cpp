#include "sql_util/table_helpers/video_saves.h"

#include <string>

#include "sql_util/table_helpers/videos.h"
#include "util/types.h"

namespace TableHelpers {

VideoSaves::VideoSaves(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

void VideoSaves::Save(Transaction& transaction, int64_t personId, int64_t videoId) {
    transaction.RunSqlStatement(
        "INSERT INTO video_saves (person_id, video_id) VALUES ($1::bigint, $2::bigint) "
        "ON CONFLICT (person_id, video_id) DO NOTHING",
        StringFromInt(personId), StringFromInt(videoId));
}

bool VideoSaves::Unsave(Transaction& transaction, int64_t personId, int64_t videoId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_saves WHERE person_id = $1::bigint AND video_id = $2::bigint "
        "RETURNING id",
        StringFromInt(personId), StringFromInt(videoId)).empty();
}

std::set<int64_t> VideoSaves::SavedAmong(
    Transaction& transaction, int64_t personId, const std::vector<int64_t>& videoIds) const {
    std::set<int64_t> saved;
    if (videoIds.empty()) {
        return saved;
    }
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT video_id FROM video_saves "
             "WHERE person_id = $1::bigint AND video_id = ANY($2::bigint[])",
             StringFromInt(personId), BigintArrayText(videoIds))) {
        saved.insert(std::stoll(row.at("video_id")));
    }
    return saved;
}

VideoSavedViews::VideoSavedViews(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t VideoSavedViews::AddView(
    Transaction& transaction, int64_t personId, std::string_view name, std::string_view stack) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO video_saved_views (person_id, name, stack) VALUES ($1::bigint, $2, $3) "
        "RETURNING id",
        StringFromInt(personId), std::string(name), std::string(stack)));
}

bool VideoSavedViews::UpdateView(
    Transaction& transaction, int64_t personId, int64_t viewId,
    std::string_view name, std::string_view stack) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE video_saved_views SET name = $3, stack = $4 "
        "WHERE id = $1::bigint AND person_id = $2::bigint RETURNING id",
        StringFromInt(viewId), StringFromInt(personId), std::string(name),
        std::string(stack)).empty();
}

bool VideoSavedViews::DeleteView(Transaction& transaction, int64_t personId, int64_t viewId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_saved_views WHERE id = $1::bigint AND person_id = $2::bigint "
        "RETURNING id",
        StringFromInt(viewId), StringFromInt(personId)).empty();
}

int64_t VideoSavedViews::FindByName(
    Transaction& transaction, int64_t personId, std::string_view name) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_saved_views WHERE person_id = $1::bigint AND name = $2",
        StringFromInt(personId), std::string(name));
    return rows.empty() ? 0 : std::stoll(rows[0].at("id"));
}

KeyValueTableArray VideoSavedViews::ListForPerson(
    Transaction& transaction, int64_t personId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, name, stack, created_at FROM video_saved_views "
        "WHERE person_id = $1::bigint ORDER BY name, id",
        StringFromInt(personId));
}

}  // namespace TableHelpers
