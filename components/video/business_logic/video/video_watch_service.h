#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/video/video_key_value_table.h"
#include "business_logic/video/video_library_service.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/videos.h"

namespace Video {

// The video that follows one under a tag that keeps an order.
struct NextVideo {
    int64_t tagId = 0;
    std::string tagName;
    // Empty when the video is the last the viewer may watch under the tag.
    std::optional<VideoRecord> video;
};

// What one person has watched and saved (finding videos, 13.8). It is theirs
// alone: every method works for the viewer it was made with and reads nobody
// else's rows.
//
// "May watch" one video is the watch page's rule (VideoAccessPolicy::CanView, as
// TableHelpers::VideoWatchCondition): whoever the page opens a video for keeps
// their position, mark and save in it, so its owner and someone who manages
// videos do in a draft, an archived video or a `link` one. The lists (saved,
// continue watching, what follows) go by the rule the library lists by
// (TableHelpers::VideoViewerCondition): a `ready` video that isn't `link`.
// Someone who may no longer watch a video doesn't see it in what they saved or
// started, and the rows stay, so it is there again when they may.
class VideoWatchService {
public:
    // A video counts as finished from this much of its length.
    static constexpr int64_t kFinishedPercent = 90;
    static constexpr size_t kMaxViewNameLength = 60;
    static constexpr size_t kMaxViewsPerPerson = 30;
    static constexpr int64_t kMaxListed = 100;

    VideoWatchService(DatabaseHelper databaseHelper, TableHelpers::VideosFilter viewer);

    // Whether the watch page opens the video for the viewer.
    bool MayWatch(Transaction& transaction, int64_t videoId) const;

    // Keeps where the viewer is. The video's own length decides whether it's
    // finished; `reportedDurationMs`, the player's, only when the video has
    // none. Watching again moves the position and leaves it finished. False,
    // and nothing kept, for a visitor or a video the viewer may not watch.
    bool SaveProgress(
        Transaction& transaction, int64_t videoId, int64_t positionMs,
        std::optional<int64_t> reportedDurationMs);

    // Mark as watched, and its undo. False as SaveProgress.
    bool MarkWatched(Transaction& transaction, int64_t videoId, bool watched);

    // The videos the viewer started and didn't finish, last watched first.
    std::vector<VideoRecord> ContinueWatching(Transaction& transaction, int64_t limit) const;

    // False as SaveProgress.
    bool Save(Transaction& transaction, int64_t videoId);
    // Works whether or not the viewer may still watch it. False for a visitor.
    bool Unsave(Transaction& transaction, int64_t videoId);
    // The saved videos the viewer may watch, last saved first.
    std::vector<VideoRecord> Saved(Transaction& transaction, int64_t limit) const;

    // Names a stack of filters (no ID), or renames or replaces one of the
    // viewer's. `stack` is kept as given. NotFound for a view that isn't the
    // viewer's, and for a visitor.
    LibraryChange SaveView(
        Transaction& transaction, std::optional<int64_t> viewId,
        std::string_view name, std::string_view stack);
    LibraryChange DeleteView(Transaction& transaction, int64_t viewId);
    // {id, name, stack, created_at} of the viewer's views, by name.
    KeyValueTableArray Views(Transaction& transaction) const;

    // For each tag the video has a place under (or for `tagId` alone), the next
    // video under it that a list would offer the viewer. Nothing when the viewer may not
    // watch the video itself.
    std::optional<std::vector<NextVideo>> Next(
        Transaction& transaction, int64_t videoId, std::optional<int64_t> tagId) const;

private:
    std::vector<VideoRecord> Listed(
        Transaction& transaction, const std::string& join, const std::string& order,
        int64_t limit) const;

    DatabaseHelper databaseHelper_;
    TableHelpers::VideosFilter viewer_;
};

}  // namespace Video
