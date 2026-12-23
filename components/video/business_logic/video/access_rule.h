#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "business_logic/video/video_access_policy.h"

namespace Video {

// What the access rule needs to know of a thing people watch, whatever kind of
// thing it is.
struct WatchableAccess {
    // Whose it is; empty for a thing that belongs to nobody in particular.
    std::optional<int64_t> ownerPersonId;
    // Whether it is out at all: a video is when it's `ready`. Until then only the
    // owner and the people who manage videos may watch.
    bool isPublished = false;
    std::string visibility;  // DbSchema::kVideoVisibility...
    std::vector<int64_t> permissionIds;
};

// The one rule for who may watch, which videos (VideoAccessPolicy) and live
// sessions both ask.
//
// The owner, an admin and a holder of manage_videos always. Everyone else only
// what is published, by its visibility: `public` anyone, `signed_in` anyone
// signed in, `permission` a holder of any permission listed for it. `link` and
// `private` nobody, nor a visibility this doesn't know.
bool MayWatch(const VideoViewer& viewer, const WatchableAccess& watchable);

}  // namespace Video
