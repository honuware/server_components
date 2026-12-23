#pragma once

#include <cstdint>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `video_access_permissions` (db_schema/video_access_permissions.h):
// which permissions open a video whose visibility is `permission`.
class VideoAccessPermissions {
public:
    explicit VideoAccessPermissions(DatabaseHelper databaseHelper);
    VideoAccessPermissions(const VideoAccessPermissions&) = default;
    VideoAccessPermissions& operator=(const VideoAccessPermissions&) = default;
    ~VideoAccessPermissions() = default;

    // Lists a permission for the video and returns the row's ID. Throws when it's
    // listed already (the pair is unique).
    int64_t AddPermission(Transaction& transaction, int64_t videoId, int64_t permissionId);

    // The row, or an empty table.
    KeyValueTable GetById(Transaction& transaction, int64_t id) const;

    // A video's rows, in the order they were added.
    KeyValueTableArray ListForVideo(Transaction& transaction, int64_t videoId) const;

    // Every row, in no particular order: the managing list matches them by
    // video_id.
    KeyValueTableArray ListAll(Transaction& transaction) const;

    // Makes the video's list exactly `permissionIds`; one given twice is kept
    // once. An empty list clears it.
    void Replace(
        Transaction& transaction, int64_t videoId, const std::vector<int64_t>& permissionIds);

    // Returns false when the permission wasn't listed for the video.
    bool DeletePermission(Transaction& transaction, int64_t videoId, int64_t permissionId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
