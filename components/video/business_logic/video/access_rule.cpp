#include "business_logic/video/access_rule.h"

#include <algorithm>

#include "db_schema/videos.h"

namespace Video {

bool MayWatch(const VideoViewer& viewer, const WatchableAccess& watchable) {
    if (viewer.ManagesVideos()) {
        return true;
    }
    if (viewer.personId.has_value() && watchable.ownerPersonId == viewer.personId) {
        return true;
    }
    if (!watchable.isPublished) {
        return false;
    }
    if (watchable.visibility == DbSchema::kVideoVisibilityPublic) {
        return true;
    }
    if (watchable.visibility == DbSchema::kVideoVisibilitySignedIn) {
        return viewer.personId.has_value();
    }
    if (watchable.visibility == DbSchema::kVideoVisibilityPermission) {
        return viewer.personId.has_value()
            && std::any_of(watchable.permissionIds.begin(), watchable.permissionIds.end(),
                   [&](int64_t id) { return viewer.permissionIds.count(id) != 0; });
    }
    return false;
}

}  // namespace Video
