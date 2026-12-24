#include "sql_util/table_helpers/video_chapters.h"

#include <string>

#include "db_schema/video_chapters.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

bool ReturnsARow(Transaction& transaction, const std::string& sql, int64_t id) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(sql, StringFromInt(id)).empty();
}

}  // namespace

ChapterKinds::ChapterKinds(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t ChapterKinds::AddKind(Transaction& transaction, const KeyValueTable& row) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kChapterKindsTable, row);
}

KeyValueTable ChapterKinds::GetKind(Transaction& transaction, int64_t kindId) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kChapterKindsTable,
        DbSchema::kChapterKindsId, StringFromInt(kindId));
}

KeyValueTableArray ChapterKinds::ListAll(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, name, icon, sort_order FROM chapter_kinds ORDER BY sort_order, name, id");
}

bool ChapterKinds::UpdateKind(
    Transaction& transaction, int64_t kindId, const KeyValueTable& changes) {
    if (GetKind(transaction, kindId).empty()) {
        return false;
    }
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kChapterKindsTable,
        DbSchema::kChapterKindsId, StringFromInt(kindId), changes);
    return true;
}

bool ChapterKinds::DeleteKind(Transaction& transaction, int64_t kindId) {
    return ReturnsARow(transaction,
        "DELETE FROM chapter_kinds WHERE id = $1::bigint RETURNING id", kindId);
}

void ChapterKinds::LockForWriting(Transaction& transaction) {
    transaction.RunSqlStatement("LOCK TABLE chapter_kinds IN SHARE ROW EXCLUSIVE MODE");
}

bool ChapterKinds::LockKind(Transaction& transaction, int64_t kindId) {
    return ReturnsARow(transaction,
        "SELECT id FROM chapter_kinds WHERE id = $1::bigint FOR UPDATE", kindId);
}

bool ChapterKinds::KeepKind(Transaction& transaction, int64_t kindId) {
    return ReturnsARow(transaction,
        "SELECT id FROM chapter_kinds WHERE id = $1::bigint FOR KEY SHARE", kindId);
}

VideoChapters::VideoChapters(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t VideoChapters::AddChapter(Transaction& transaction, const KeyValueTable& row) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kVideoChaptersTable, row);
}

KeyValueTableArray VideoChapters::ListForVideo(Transaction& transaction, int64_t videoId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT c.id, c.video_id, c.start_ms, c.title, c.chapter_kind_id, "
        "COALESCE(k.name::text, '') AS kind_name, COALESCE(k.icon, '') AS kind_icon "
        "FROM video_chapters c LEFT JOIN chapter_kinds k ON k.id = c.chapter_kind_id "
        "WHERE c.video_id = $1::bigint ORDER BY c.start_ms",
        StringFromInt(videoId));
}

bool VideoChapters::UpdateChapter(
    Transaction& transaction, int64_t chapterId, const KeyValueTable& changes) {
    if (!ReturnsARow(transaction,
            "SELECT id FROM video_chapters WHERE id = $1::bigint", chapterId)) {
        return false;
    }
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kVideoChaptersTable,
        DbSchema::kVideoChaptersId, StringFromInt(chapterId), changes);
    return true;
}

int64_t VideoChapters::CountOfKind(Transaction& transaction, int64_t kindId) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM video_chapters WHERE chapter_kind_id = $1::bigint",
        StringFromInt(kindId)));
}

void VideoChapters::DeleteForVideo(Transaction& transaction, int64_t videoId) {
    transaction.RunSqlStatement(
        "DELETE FROM video_chapters WHERE video_id = $1::bigint", StringFromInt(videoId));
}

}  // namespace TableHelpers
