#pragma once

#include <cstdint>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `chapter_kinds` (db_schema/video_chapters.h).
class ChapterKinds {
public:
    explicit ChapterKinds(DatabaseHelper databaseHelper);

    int64_t AddKind(Transaction& transaction, const KeyValueTable& row);
    // The row, or an empty table.
    KeyValueTable GetKind(Transaction& transaction, int64_t kindId) const;
    // In the order people put them.
    KeyValueTableArray ListAll(Transaction& transaction) const;
    // False when there's no such kind.
    bool UpdateKind(Transaction& transaction, int64_t kindId, const KeyValueTable& changes);
    // False when there's no such kind. The database would delete its chapters
    // with it: Video::ChapterService checks for them first.
    bool DeleteKind(Transaction& transaction, int64_t kindId);

    // Until the transaction ends, no other one can add, change or delete a kind.
    void LockForWriting(Transaction& transaction);
    // Until the transaction ends, no other one can delete the kind or give a
    // chapter to it. False when there's no such kind.
    bool LockKind(Transaction& transaction, int64_t kindId);
    // Until the transaction ends, the kind can't be deleted. False when there's
    // no such kind, one deleted a moment ago included.
    bool KeepKind(Transaction& transaction, int64_t kindId);

private:
    DatabaseHelper databaseHelper_;
};

// CRUD for `video_chapters`.
class VideoChapters {
public:
    explicit VideoChapters(DatabaseHelper databaseHelper);

    int64_t AddChapter(Transaction& transaction, const KeyValueTable& row);
    // A video's chapters from first to last, each with its kind's kind_name and
    // kind_icon ("" when it has none).
    KeyValueTableArray ListForVideo(Transaction& transaction, int64_t videoId) const;
    // False when there's no such chapter.
    bool UpdateChapter(Transaction& transaction, int64_t chapterId, const KeyValueTable& changes);
    int64_t CountOfKind(Transaction& transaction, int64_t kindId) const;
    void DeleteForVideo(Transaction& transaction, int64_t videoId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
