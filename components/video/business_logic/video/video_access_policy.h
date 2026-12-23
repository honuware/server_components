#pragma once

#include <cstdint>
#include <optional>
#include <set>

#include "business_logic/video/effective_permissions_provider.h"
#include "business_logic/video/video_key_value_table.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

// Who is asking.
struct VideoViewer {
    std::optional<int64_t> personId;  // empty: signed out
    bool isAdmin = false;
    std::set<int64_t> permissionIds;
    bool holdsManageVideos = false;

    // Manages every video, and so may watch every video.
    bool ManagesVideos() const { return isAdmin || holdsManageVideos; }
};

// Reads what a signed-in person may do. manage_videos is found by its name; an
// app that never seeded it has nobody holding it.
VideoViewer MakeSignedInViewer(
    Transaction& transaction,
    DatabaseHelper databaseHelper,
    const EffectivePermissionsProvider& permissions,
    int64_t personId,
    bool isAdmin);

// Who may watch which video, by the rule live sessions share (MayWatch in
// access_rule.h). The routes ask it, and TableHelpers::VideosFilter::ForViewer says the same in SQL for lists (a test
// holds the two together).
class VideoAccessPolicy {
public:
    // The owner, an admin and a holder of manage_videos always. Everyone else
    // only a `ready` video, by its visibility: `public` anyone, `signed_in`
    // anyone signed in, `permission` a holder of any permission listed for it.
    // `link` and `private` nobody, nor a status or visibility this doesn't know.
    static bool CanView(const VideoViewer& viewer, const VideoRecord& video);

    // Whether a working share link opens the video, for anyone who has it: a
    // `ready` video that isn't `private`.
    static bool CanViewThroughShareLink(const VideoRecord& video);
};

}  // namespace Video
