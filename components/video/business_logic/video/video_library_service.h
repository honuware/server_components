#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

// How a change to the library's categories, tags or a person's views came out.
struct LibraryChange {
    enum class Outcome {
        Done,
        NotFound,
        Invalid,   // 400: `field` and `message` say what
        Conflict,  // 409: fine in itself, and can't be done as things stand
    };

    Outcome outcome = Outcome::Done;
    int64_t id = 0;
    std::string field;
    std::string message;
};

// The rules for the categories and tags videos are filed under. Who may change
// them is the routes' question.
class VideoLibraryService {
public:
    static constexpr size_t kMaxNameLength = 50;

    explicit VideoLibraryService(DatabaseHelper databaseHelper);

    // Makes a category (no ID) or renames one. Invalid for a name another has.
    LibraryChange SaveCategory(
        Transaction& transaction, std::optional<int64_t> categoryId, std::string_view name);

    // The categories' order, whole. Conflict when the IDs aren't exactly the
    // categories there are: someone added or deleted one meanwhile.
    LibraryChange ReorderCategories(
        Transaction& transaction, const std::vector<int64_t>& categoryIds);

    // Conflict while a video is in it: its videos are moved first.
    LibraryChange DeleteCategory(Transaction& transaction, int64_t categoryId);

    // Invalid for a name another tag has: those two are merged instead.
    LibraryChange RenameTag(Transaction& transaction, int64_t tagId, std::string_view name);

    // Puts the videos of `fromTagId` under `intoTagId`, which keeps its order,
    // and deletes the first.
    LibraryChange MergeTags(Transaction& transaction, int64_t fromTagId, int64_t intoTagId);

    // Takes the tag off its videos and deletes it.
    LibraryChange DeleteTag(Transaction& transaction, int64_t tagId);

    // The order of a tag's videos, whole. Conflict when the IDs aren't exactly
    // the tag's videos, each once: saving it would drop a video someone just
    // added from the order without anyone seeing. An empty list for a tag that
    // has videos is the same conflict; ClearTagOrder is how a tag stops
    // keeping one.
    LibraryChange SaveTagOrder(
        Transaction& transaction, int64_t tagId, const std::vector<int64_t>& videoIds);
    LibraryChange ClearTagOrder(Transaction& transaction, int64_t tagId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Video
