#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"
#include "sql_util/table_helpers/videos.h"

namespace TableHelpers {

// Rows of `video_tags` and `video_tag_assignments` (db_schema/video_library.h).
// A name is given already trimmed: the table refuses outer spaces.
class VideoTags {
public:
    explicit VideoTags(DatabaseHelper databaseHelper);

    // The ID of the tag with this name, whatever its capitals; made when there
    // isn't one. An existing tag keeps the capitals it has.
    int64_t FindOrCreate(Transaction& transaction, std::string_view name);

    // The ID of the tag with this name, or 0.
    int64_t FindByName(Transaction& transaction, std::string_view name) const;

    // {id, name}, or an empty table.
    KeyValueTable GetTag(Transaction& transaction, int64_t tagId) const;

    // {id, name, video_count, ordered}, by name. `ordered` is "t" when any of
    // its videos has a position. The count is of every video.
    KeyValueTableArray ListAll(Transaction& transaction) const;

    // The same list for an instructor who doesn't manage videos: only the tags
    // of videos they may watch or are an instructor of, counting only those. A
    // tag found only on a video they can't see isn't there at all.
    KeyValueTableArray ListForInstructor(
        Transaction& transaction, const VideosFilter& viewer, int64_t personId) const;

    // Of the tag's videos, those that person may watch or is an instructor of,
    // by ID. The rest they put in order without being told what they are.
    std::vector<int64_t> VideoIdsShownTo(
        Transaction& transaction, int64_t tagId, const VideosFilter& viewer, int64_t personId) const;

    // False when there's no such tag. Throws for a name another tag has.
    bool RenameTag(Transaction& transaction, int64_t tagId, std::string_view name);

    // Deletes the tag and takes it off its videos. False when there's none.
    bool DeleteTag(Transaction& transaction, int64_t tagId);

    // Moves the videos of `fromTagId` under `intoTagId` and deletes the first.
    // The tag that stays keeps its order: a video that comes over has no
    // position there, and one that had both keeps the staying tag's.
    void Merge(Transaction& transaction, int64_t fromTagId, int64_t intoTagId);

    // Makes these the video's tags. A tag it keeps keeps its position.
    void ReplaceForVideo(
        Transaction& transaction, int64_t videoId, const std::vector<int64_t>& tagIds);

    // {video_id, tag_id, name, position} for each of the videos, by name.
    KeyValueTableArray ListForVideos(
        Transaction& transaction, const std::vector<int64_t>& videoIds) const;

    // {video_id, title, status, position}: every video with the tag, the ones
    // with a position first and in that order, then newest first.
    KeyValueTableArray ListVideosOfTag(Transaction& transaction, int64_t tagId) const;

    // Numbers the tag's videos 1, 2, 3 in the order given. A video of the tag
    // that isn't named loses its position.
    void SaveOrder(Transaction& transaction, int64_t tagId, const std::vector<int64_t>& videoIds);

    // Locks the tag's row until the transaction ends, so two people saving its
    // order take turns. False when it isn't there.
    bool LockTag(Transaction& transaction, int64_t tagId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
