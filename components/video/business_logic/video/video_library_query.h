#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/video/video_key_value_table.h"
#include "business_logic/video/video_library_settings.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/videos.h"

namespace Video {

// The filters of the videos page (finding videos, 13.2).
//
// A stack is an ordered list of levels. Within a level any choice matches, and
// each level narrows the one before it: two Tag levels ask for videos with a tag
// from each. Instructor, Category and Tag levels also group: opening a group of
// one shows the groups of the next. Date comes after them all, whether or not
// anything else is chosen, as a year, then a month, then a day, in the site's
// time zone, by when the video was added.
enum class LevelKind {
    Instructor,  // people's IDs
    Category,
    Tag,
    NewVideos,   // no IDs: added in the last VideoLibrarySettings::newVideoDays
    NotWatched,  // no IDs: not finished by whoever is signed in
    Saved,       // no IDs: saved by whoever is signed in
};

struct StackLevel {
    LevelKind kind = LevelKind::Tag;
    std::vector<int64_t> ids;
};

struct LibraryRequest {
    std::vector<StackLevel> levels;
    // The group opened in each Instructor, Category or Tag level so far, from
    // the first. NewVideos, NotWatched and Saved make no groups and are skipped.
    std::vector<int64_t> open;
    // A day needs a month and a month needs a year.
    std::optional<int64_t> year;
    std::optional<int64_t> month;
    std::optional<int64_t> day;
    // Words, each of which must be in the title, the description, a tag, the
    // category or an instructor's name.
    std::string search;
};

// What is wrong with a request: a 400 that names the problem. Nothing wrong
// when the message is empty.
struct LibraryProblem {
    std::string field;
    std::string message;

    bool Ok() const { return message.empty(); }
};

// The stack as the routes take it in an address: levels apart by ';', a level
// its kind and then its IDs, "instructor:3,4;category:1,2;tag:7;new;unwatched;saved".
// Empty text is no levels.
LibraryProblem ParseStack(std::string_view text, std::vector<StackLevel>& levels);
// The opened groups, "3;1". Empty text is none.
LibraryProblem ParseOpenGroups(std::string_view text, std::vector<int64_t>& open);
// "instructor", "category" or "tag"; nothing for anything else.
std::optional<LevelKind> GroupingKindFromName(std::string_view name);

struct LibraryGroup {
    // The instructor's, category's or tag's ID; for a date, the year, month or day.
    int64_t id = 0;
    std::string name;
    int64_t videoCount = 0;
};

struct LibraryGroups {
    LibraryProblem problem;
    // "instructor", "category", "tag", "year", "month" or "day".
    std::string kind;
    // Chosen groups in the order they were chosen, dates newest first. A group
    // with no videos is left out.
    std::vector<LibraryGroup> groups;
};

struct LibraryPage {
    LibraryProblem problem;
    std::vector<VideoRecord> videos;
    int64_t total = 0;
};

struct LibrarySuggestions {
    LibraryProblem problem;
    std::vector<LibraryGroup> items;
    // How many choices there are whatever was typed, so the page knows whether
    // to show them all without typing.
    int64_t total = 0;
};

// Answers for one viewer. Every answer counts only the videos that viewer may
// be shown, by TableHelpers::VideoViewerCondition, the rule /api/videos lists by,
// inside the same query: a tag, category or instructor found only on videos they
// can't watch is, to them, not there. An ID they can't see is refused in the
// words an ID that doesn't exist is.
class VideoLibraryQuery {
public:
    static constexpr size_t kMaxLevels = 6;
    static constexpr size_t kMaxChoicesInLevel = 20;
    static constexpr size_t kMaxTextLength = 100;
    static constexpr int64_t kMaxSuggestions = 50;

    VideoLibraryQuery(
        DatabaseHelper databaseHelper, TableHelpers::VideosFilter viewer,
        VideoLibrarySettings settings);

    // The groups under the groups opened so far: the next Instructor, Category
    // or Tag level's, each with its number of videos, in one query however many
    // there are. With every such level opened, the years that have videos; with
    // a year, its months; with a month, its days.
    LibraryGroups Groups(Transaction& transaction, const LibraryRequest& request) const;

    // One page (the first is 1) of what the stack, the opened groups, the date
    // and the search leave, with the total. In the order of the last Tag level
    // whose tag sets one, then videos without a position, then newest added
    // first, then highest ID.
    LibraryPage Videos(
        Transaction& transaction, const LibraryRequest& request,
        int64_t page, int64_t pageSize) const;

    // The choices for one more level of `kind`: those found among the videos
    // the request leaves, less any chosen in a level of that kind already. The
    // typed text matches anywhere in a name; names with a word that starts
    // with it come first, then the most used.
    LibrarySuggestions Suggestions(
        Transaction& transaction, const LibraryRequest& request, LevelKind kind,
        std::string_view typedText, int64_t limit) const;

private:
    LibraryProblem Check(Transaction& transaction, const LibraryRequest& request) const;
    std::string Narrowing(
        const LibraryRequest& request, ExecParamsHelper& params, bool withDate) const;
    std::string LocalAddedTime(ExecParamsHelper& params) const;

    DatabaseHelper databaseHelper_;
    TableHelpers::VideosFilter viewer_;
    VideoLibrarySettings settings_;
};

}  // namespace Video
