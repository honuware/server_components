#include "sql_util/table_helpers/video_categories.h"

#include <string>

#include "sql_util/table_helpers/videos.h"
#include "util/types.h"

namespace TableHelpers {

VideoCategories::VideoCategories(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t VideoCategories::AddCategory(Transaction& transaction, std::string_view name) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO video_categories (name, sort_order) "
        "SELECT $1::citext, COALESCE(max(sort_order), 0) + 1 FROM video_categories RETURNING id",
        std::string(name)));
}

KeyValueTable VideoCategories::GetCategory(Transaction& transaction, int64_t categoryId) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, name::text AS name, sort_order FROM video_categories WHERE id = $1::bigint",
        StringFromInt(categoryId));
    return rows.empty() ? KeyValueTable() : rows[0];
}

int64_t VideoCategories::FindByName(Transaction& transaction, std::string_view name) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_categories WHERE name = $1::citext", std::string(name));
    return rows.empty() ? 0 : std::stoll(rows[0].at("id"));
}

KeyValueTableArray VideoCategories::ListAll(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT c.id, c.name::text AS name, c.sort_order, "
        "(SELECT count(*) FROM videos v WHERE v.category_id = c.id) AS video_count "
        "FROM video_categories c ORDER BY c.sort_order, c.name, c.id");
}

KeyValueTableArray VideoCategories::ListForInstructor(
    Transaction& transaction, const VideosFilter& viewer, int64_t personId) const {
    ExecParamsHelper params;
    const std::string person = params.AddParam(StringFromInt(personId));
    const std::string access = VideoViewerCondition(viewer, params);
    return transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
        "SELECT c.id, c.name::text AS name, c.sort_order, "
        "(SELECT count(*) FROM videos v WHERE v.category_id = c.id AND "
            "(" + access + " OR EXISTS (SELECT 1 FROM video_instructors i "
            "WHERE i.video_id = v.id AND i.person_id = " + person + "::bigint))"
            ") AS video_count FROM video_categories c ORDER BY c.sort_order, c.name, c.id",
        params);
}

bool VideoCategories::RenameCategory(
    Transaction& transaction, int64_t categoryId, std::string_view name) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE video_categories SET name = $2 WHERE id = $1::bigint RETURNING id",
        StringFromInt(categoryId), std::string(name)).empty();
}

bool VideoCategories::DeleteCategory(Transaction& transaction, int64_t categoryId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_categories WHERE id = $1::bigint RETURNING id",
        StringFromInt(categoryId)).empty();
}

int64_t VideoCategories::CountVideos(Transaction& transaction, int64_t categoryId) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM videos WHERE category_id = $1::bigint", StringFromInt(categoryId)));
}

void VideoCategories::SaveOrder(
    Transaction& transaction, const std::vector<int64_t>& categoryIds) {
    transaction.RunSqlStatement(
        "UPDATE video_categories c SET sort_order = o.place "
        "FROM unnest($1::bigint[]) WITH ORDINALITY AS o (id, place) WHERE c.id = o.id",
        BigintArrayText(categoryIds));
}

bool VideoCategories::LockCategory(Transaction& transaction, int64_t categoryId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM video_categories WHERE id = $1::bigint FOR UPDATE",
        StringFromInt(categoryId)).empty();
}

}  // namespace TableHelpers
