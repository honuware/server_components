#pragma once

#include <cstdint>
#include <set>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Rows of `video_saves` (db_schema/video_library.h): the videos a person saved.
// Every method takes the person, and none reads across people.
class VideoSaves {
public:
    explicit VideoSaves(DatabaseHelper databaseHelper);

    // Saving twice is saving once.
    void Save(Transaction& transaction, int64_t personId, int64_t videoId);

    // False when it wasn't saved.
    bool Unsave(Transaction& transaction, int64_t personId, int64_t videoId);

    // Which of these videos the person saved.
    std::set<int64_t> SavedAmong(
        Transaction& transaction, int64_t personId, const std::vector<int64_t>& videoIds) const;

private:
    DatabaseHelper databaseHelper_;
};

// Rows of `video_saved_views`: the stacks of filters a person named. A row is
// reached only with its person's ID, so nobody opens another's by guessing.
class VideoSavedViews {
public:
    explicit VideoSavedViews(DatabaseHelper databaseHelper);

    // Returns the new view's ID. Throws for a name the person already uses.
    int64_t AddView(
        Transaction& transaction, int64_t personId, std::string_view name, std::string_view stack);

    // False when the person has no such view.
    bool UpdateView(
        Transaction& transaction, int64_t personId, int64_t viewId,
        std::string_view name, std::string_view stack);
    bool DeleteView(Transaction& transaction, int64_t personId, int64_t viewId);

    // The person's view with this name, or 0.
    int64_t FindByName(Transaction& transaction, int64_t personId, std::string_view name) const;

    // {id, name, stack, created_at}, by name.
    KeyValueTableArray ListForPerson(Transaction& transaction, int64_t personId) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
