#pragma once

#include <cstdint>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Rows of `video_watches` (db_schema/video_library.h): how far one person got in
// one video. Every method takes the person, and none reads across people.
class VideoWatches {
public:
    explicit VideoWatches(DatabaseHelper databaseHelper);

    // Records where the person is now. `finishes` marks the video finished; a
    // video already finished stays so whatever is passed.
    void SaveProgress(
        Transaction& transaction, int64_t personId, int64_t videoId, int64_t positionMs,
        bool finishes);

    // Marks the video finished, or not finished, and leaves the position alone.
    void SetFinished(Transaction& transaction, int64_t personId, int64_t videoId, bool finished);

    // {person_id, video_id, position_ms, last_watched_at, finished_at}, or empty.
    KeyValueTable GetWatch(Transaction& transaction, int64_t personId, int64_t videoId) const;

    // The person's rows for these videos.
    KeyValueTableArray ListForVideos(
        Transaction& transaction, int64_t personId, const std::vector<int64_t>& videoIds) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
