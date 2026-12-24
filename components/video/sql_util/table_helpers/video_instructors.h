#pragma once

#include <cstdint>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Rows of `video_instructors` (db_schema/video_library.h): who teaches a video.
class VideoInstructors {
public:
    explicit VideoInstructors(DatabaseHelper databaseHelper);

    // Makes these the video's instructors, in this order. A person named twice
    // counts once.
    void Replace(Transaction& transaction, int64_t videoId, const std::vector<int64_t>& personIds);

    // The video's instructors' IDs, in their order.
    std::vector<int64_t> ListPersonIds(Transaction& transaction, int64_t videoId) const;

    // {video_id, person_id, name} for each of the videos, in each video's order.
    // The name is the person's first and last name and nothing else about them.
    KeyValueTableArray ListForVideos(
        Transaction& transaction, const std::vector<int64_t>& videoIds) const;

    bool IsInstructor(Transaction& transaction, int64_t videoId, int64_t personId) const;

    // Whether the person teaches any video at all.
    bool TeachesAny(Transaction& transaction, int64_t personId) const;

    // Whether a video the person teaches has the tag.
    bool TeachesVideoWithTag(Transaction& transaction, int64_t personId, int64_t tagId) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
