#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"
#include "sql_util/table_helpers/videos.h"

namespace TableHelpers {

// Rows of `video_categories` (db_schema/video_library.h). What a valid name is,
// and that a category in use stays, belong to Video::VideoLibraryService.
class VideoCategories {
public:
    explicit VideoCategories(DatabaseHelper databaseHelper);

    // Adds it after the others and returns its ID. Throws for a name that's taken.
    int64_t AddCategory(Transaction& transaction, std::string_view name);

    // The row, or an empty table.
    KeyValueTable GetCategory(Transaction& transaction, int64_t categoryId) const;

    // The ID of the category with this name, whatever its capitals, or 0.
    int64_t FindByName(Transaction& transaction, std::string_view name) const;

    // {id, name, sort_order, video_count}, in their order. The count is of every
    // video, whoever may watch it: this is the managing list.
    KeyValueTableArray ListAll(Transaction& transaction) const;

    // The same list for an instructor who doesn't manage videos. Every category
    // is there, as they file their videos under any of them; the count is only
    // of videos they may watch or are an instructor of.
    KeyValueTableArray ListForInstructor(
        Transaction& transaction, const VideosFilter& viewer, int64_t personId) const;

    // False when there's no such category.
    bool RenameCategory(Transaction& transaction, int64_t categoryId, std::string_view name);

    // Deletes the row and, through the foreign key, every video in it: ask
    // CountVideos first. False when there's no such category.
    bool DeleteCategory(Transaction& transaction, int64_t categoryId);

    // Videos in the category, of any status.
    int64_t CountVideos(Transaction& transaction, int64_t categoryId) const;

    // Puts the categories in the order given. One it doesn't name keeps its
    // number.
    void SaveOrder(Transaction& transaction, const std::vector<int64_t>& categoryIds);

    // Locks the row until the transaction ends, so a delete and a video being
    // filed under it wait for each other. False when it isn't there.
    bool LockCategory(Transaction& transaction, int64_t categoryId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
