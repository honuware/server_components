#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Which videos Videos::ListPage returns.
struct VideosFilter {
    // Every video, whatever its status and visibility: the managing list.
    static VideosFilter Everything();

    // What one viewer is offered: `ready` videos they may watch. The rule is
    // Video::VideoAccessPolicy's, written in SQL so that paging and the total are
    // right, less the videos a list never shows: `link` ones, to anyone, and
    // drafts and archived ones, even to someone who could open them. A test
    // checks the two agree for every viewer, status and visibility.
    // `viewerPersonId` is empty when signed out; `managesVideos` is an admin or a
    // holder of manage_videos.
    static VideosFilter ForViewer(
        std::optional<int64_t> viewerPersonId,
        bool managesVideos,
        std::vector<int64_t> permissionIds);

    bool everything = false;
    std::optional<int64_t> viewerPersonId;
    bool managesVideos = false;
    std::vector<int64_t> permissionIds;
};

// The filter as a condition on `videos v`, in brackets, for a query that joins
// other things to the videos someone may be shown: the library's groups, counts
// and suggestions go through the very rule the list does. Its values become
// parameters.
std::string VideoViewerCondition(const VideosFilter& filter, ExecParamsHelper& params);

// Whether the viewer may open `videos v` on its watch page, in brackets:
// Video::VideoAccessPolicy::CanView in SQL. That is what a list offers them and
// also, whatever its status or visibility, a video that is theirs, and any video
// for someone who manages videos. For what a person does with one video they
// are watching (their position, a save, what follows it); a list goes by
// VideoViewerCondition. A test checks it agrees with CanView.
std::string VideoWatchCondition(const VideosFilter& filter, ExecParamsHelper& params);

// "{1,2}", which Postgres reads as a bigint[].
std::string BigintArrayText(const std::vector<int64_t>& values);

// CRUD for `videos` (db_schema/videos.h). Who may do what, and what a valid
// video is, belong to Video::VideoAccessPolicy and Video::VideoService; this
// class only reads and writes rows.
class Videos {
public:
    explicit Videos(DatabaseHelper databaseHelper);
    Videos(const Videos&) = default;
    Videos& operator=(const Videos&) = default;
    ~Videos() = default;

    // Adds a video and returns its ID. An empty duration_ms, category_id or
    // added_at is null.
    int64_t AddVideo(Transaction& transaction, const KeyValueTable& video);

    // The row, or an empty table.
    KeyValueTable GetVideo(Transaction& transaction, int64_t videoId) const;

    // Changes the columns given and stamps updated_at. An empty duration_ms,
    // category_id or added_at clears it. Returns false when there's no such video. Throws for the ID and
    // the times, which aren't the caller's to set.
    bool UpdateVideo(
        Transaction& transaction, int64_t videoId, const KeyValueTable& changes);

    // Deletes the video and, through their foreign keys, its sources,
    // permissions and share links. Returns false when there's no such video.
    bool DeleteVideo(Transaction& transaction, int64_t videoId);

    // One page (the first is 1), newest first; videos added at the same moment
    // come highest ID first, so none is repeated or skipped between pages.
    // `totalCount`, when given, gets the number on every page together, also when
    // this page is past the end.
    KeyValueTableArray ListPage(
        Transaction& transaction,
        const VideosFilter& filter,
        int64_t page,
        int64_t pageSize,
        int64_t* totalCount = nullptr) const;

    // Every video the filter lets through, in ListPage's order.
    KeyValueTableArray ListAll(
        Transaction& transaction, const VideosFilter& filter) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
