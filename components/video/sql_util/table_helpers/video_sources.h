#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `video_sources` (db_schema/video_sources.h): where a video is hosted.
// Provider IDs and addresses are strings the whole way, so an all-digit ID keeps
// its leading zeros.
class VideoSources {
public:
    explicit VideoSources(DatabaseHelper databaseHelper);
    VideoSources(const VideoSources&) = default;
    VideoSources& operator=(const VideoSources&) = default;
    ~VideoSources() = default;

    // Adds a source and returns its ID. Add it without is_primary and call
    // SetPrimary to make it the one that plays: the database refuses a second
    // primary.
    int64_t AddSource(Transaction& transaction, const KeyValueTable& source);

    // The row, or an empty table.
    KeyValueTable GetSource(Transaction& transaction, int64_t sourceId) const;

    // The video's primary source, or an empty table when it has none.
    KeyValueTable GetPrimary(Transaction& transaction, int64_t videoId) const;

    // A video's sources, oldest first.
    KeyValueTableArray ListForVideo(Transaction& transaction, int64_t videoId) const;

    // Every video's primary source, in no particular order: the managing list
    // matches them by video_id.
    KeyValueTableArray ListPrimaries(Transaction& transaction) const;

    // Changes the provider, the ID or address, or the MIME type. Returns false
    // when there's no such source. Throws for any other column: SetPrimary moves
    // the primary mark, and a source never changes video.
    bool UpdateSource(
        Transaction& transaction, int64_t sourceId, const KeyValueTable& changes);

    // Makes this the video's primary source and unmarks the one that was, both or
    // neither (the caller's transaction). Two at once wait for each other on the
    // video's row. Returns false, changing nothing, when the source isn't one of
    // this video's.
    bool SetPrimary(Transaction& transaction, int64_t videoId, int64_t sourceId);

    // Returns false when there's no such source. Deleting the primary one leaves
    // the video with none.
    bool DeleteSource(Transaction& transaction, int64_t sourceId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
