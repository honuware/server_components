#pragma once

#include <cstdint>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

// Who can be named as a video's instructor.
//
// A seam, as EffectivePermissionsProvider is, because only the app knows who its
// teachers are: a studio's providers, say. An app registers its own with
// webApp.SetService<Video::VideoInstructorSource>(...). Without one no instructor
// is offered and none can be added to a video.
class VideoInstructorSource {
public:
    virtual ~VideoInstructorSource() = default;

    // The people's IDs, in any order. Only their names are ever shown.
    virtual std::vector<int64_t> GetInstructorPersonIds(
        Transaction& transaction, DatabaseHelper databaseHelper) const = 0;
};

}  // namespace Video
