#include "business_logic/video/video_library_service.h"

#include <algorithm>
#include <set>
#include <utility>

#include "business_logic/video/text_rules.h"
#include "sql_util/table_helpers/video_categories.h"
#include "sql_util/table_helpers/video_tags.h"
#include "util/types.h"

namespace Video {

namespace {

using Outcome = LibraryChange::Outcome;

LibraryChange Change(Outcome outcome, std::string field = {}, std::string message = {}) {
    LibraryChange change;
    change.outcome = outcome;
    change.field = std::move(field);
    change.message = std::move(message);
    return change;
}

LibraryChange Done(int64_t id) {
    LibraryChange change;
    change.id = id;
    return change;
}

// The name as it will be kept, or what is wrong with it.
LibraryChange CheckName(std::string_view given, std::string& name) {
    name = Trimmed(given);
    if (name.empty()) {
        return Change(Outcome::Invalid, "name", "Give it a name.");
    }
    switch (CheckText(name, VideoLibraryService::kMaxNameLength, LineBreaks::Refused)) {
        case TextProblem::None:
            break;
        case TextProblem::TooLong:
            return Change(Outcome::Invalid, "name", "The name is too long: 50 characters at most.");
        case TextProblem::BadCharacter:
            return Change(Outcome::Invalid, "name", "The name has a character that can't be saved.");
    }
    return {};
}

// Whether `given` is exactly `actual`, each once, in any order.
bool IsTheSameSet(const std::vector<int64_t>& given, const std::set<int64_t>& actual) {
    return given.size() == actual.size()
        && std::set<int64_t>(given.begin(), given.end()) == actual;
}

}  // namespace

VideoLibraryService::VideoLibraryService(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

LibraryChange VideoLibraryService::SaveCategory(
    Transaction& transaction, std::optional<int64_t> categoryId, std::string_view given) {
    TableHelpers::VideoCategories categories(databaseHelper_);
    if (categoryId.has_value() && categories.GetCategory(transaction, *categoryId).empty()) {
        return Change(Outcome::NotFound);
    }
    std::string name;
    const LibraryChange problem = CheckName(given, name);
    if (problem.outcome != Outcome::Done) {
        return problem;
    }
    // Two saves of one new name at once: the table's unique constraint refuses
    // the second, which then answers 500 rather than make a second category.
    const int64_t sameName = categories.FindByName(transaction, name);
    if (sameName != 0 && sameName != categoryId.value_or(0)) {
        return Change(Outcome::Invalid, "name", "There is already a category with that name.");
    }
    if (!categoryId.has_value()) {
        return Done(categories.AddCategory(transaction, name));
    }
    categories.RenameCategory(transaction, *categoryId, name);
    return Done(*categoryId);
}

LibraryChange VideoLibraryService::ReorderCategories(
    Transaction& transaction, const std::vector<int64_t>& categoryIds) {
    TableHelpers::VideoCategories categories(databaseHelper_);
    std::set<int64_t> actual;
    for (const KeyValueTable& row : categories.ListAll(transaction)) {
        actual.insert(std::stoll(row.at("id")));
    }
    if (!IsTheSameSet(categoryIds, actual)) {
        return Change(Outcome::Conflict, "ids",
            "The categories have changed since the list was read. Read it again.");
    }
    categories.SaveOrder(transaction, categoryIds);
    return {};
}

LibraryChange VideoLibraryService::DeleteCategory(Transaction& transaction, int64_t categoryId) {
    TableHelpers::VideoCategories categories(databaseHelper_);
    // Locked before its videos are counted: a save that files a video under it
    // locks it too (VideoService), so one of the two waits for the other.
    if (!categories.LockCategory(transaction, categoryId)) {
        return Change(Outcome::NotFound);
    }
    const int64_t videos = categories.CountVideos(transaction, categoryId);
    if (videos > 0) {
        return Change(Outcome::Conflict, "id",
            videos == 1
                ? std::string("1 video is in this category. Move it to another first.")
                : StringFromInt(videos) + " videos are in this category. Move them to another first.");
    }
    categories.DeleteCategory(transaction, categoryId);
    return Done(categoryId);
}

LibraryChange VideoLibraryService::RenameTag(
    Transaction& transaction, int64_t tagId, std::string_view given) {
    TableHelpers::VideoTags tags(databaseHelper_);
    if (tags.GetTag(transaction, tagId).empty()) {
        return Change(Outcome::NotFound);
    }
    std::string name;
    const LibraryChange problem = CheckName(given, name);
    if (problem.outcome != Outcome::Done) {
        return problem;
    }
    const int64_t sameName = tags.FindByName(transaction, name);
    if (sameName != 0 && sameName != tagId) {
        return Change(Outcome::Invalid, "name",
            "There is already a tag with that name. Merge the two instead.");
    }
    tags.RenameTag(transaction, tagId, name);
    return Done(tagId);
}

LibraryChange VideoLibraryService::MergeTags(
    Transaction& transaction, int64_t fromTagId, int64_t intoTagId) {
    if (fromTagId == intoTagId) {
        return Change(Outcome::Invalid, "into_id", "A tag can't be merged into itself.");
    }
    TableHelpers::VideoTags tags(databaseHelper_);
    // In ID order, so two merges the opposite way round can't wait on each other.
    const bool hasBoth = tags.LockTag(transaction, std::min(fromTagId, intoTagId))
        && tags.LockTag(transaction, std::max(fromTagId, intoTagId));
    if (!hasBoth) {
        return Change(Outcome::NotFound);
    }
    tags.Merge(transaction, fromTagId, intoTagId);
    return Done(intoTagId);
}

LibraryChange VideoLibraryService::DeleteTag(Transaction& transaction, int64_t tagId) {
    return TableHelpers::VideoTags(databaseHelper_).DeleteTag(transaction, tagId)
        ? Done(tagId) : Change(Outcome::NotFound);
}

LibraryChange VideoLibraryService::SaveTagOrder(
    Transaction& transaction, int64_t tagId, const std::vector<int64_t>& videoIds) {
    TableHelpers::VideoTags tags(databaseHelper_);
    if (!tags.LockTag(transaction, tagId)) {
        return Change(Outcome::NotFound);
    }
    std::set<int64_t> actual;
    for (const KeyValueTable& row : tags.ListVideosOfTag(transaction, tagId)) {
        actual.insert(std::stoll(row.at("video_id")));
    }
    if (!IsTheSameSet(videoIds, actual)) {
        return Change(Outcome::Conflict, "video_ids",
            "The tag's videos have changed since the list was read. Here they are now.");
    }
    tags.SaveOrder(transaction, tagId, videoIds);
    return Done(tagId);
}

LibraryChange VideoLibraryService::ClearTagOrder(Transaction& transaction, int64_t tagId) {
    TableHelpers::VideoTags tags(databaseHelper_);
    if (!tags.LockTag(transaction, tagId)) {
        return Change(Outcome::NotFound);
    }
    tags.SaveOrder(transaction, tagId, {});
    return Done(tagId);
}

}  // namespace Video
