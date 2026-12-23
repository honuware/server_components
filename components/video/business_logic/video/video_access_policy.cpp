#include "business_logic/video/video_access_policy.h"

#include <algorithm>
#include <string>
#include <vector>

#include "db_schema/videos.h"

namespace Video {

VideoViewer MakeSignedInViewer(
    Transaction& transaction,
    DatabaseHelper databaseHelper,
    const EffectivePermissionsProvider& permissions,
    int64_t personId,
    bool isAdmin) {
    VideoViewer viewer;
    viewer.personId = personId;
    viewer.isAdmin = isAdmin;
    const std::vector<int64_t> ids =
        permissions.GetEffectivePermissionIds(transaction, databaseHelper, personId);
    viewer.permissionIds.insert(ids.begin(), ids.end());
    // Not TableHelpers::Permissions::GetPermission, which throws when there is no
    // such permission.
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT id FROM permissions WHERE name = $1",
             std::string(DbSchema::kPermissionManageVideos))) {
        if (viewer.permissionIds.count(std::stoll(row.at("id"))) != 0) {
            viewer.holdsManageVideos = true;
        }
    }
    return viewer;
}

bool VideoAccessPolicy::CanView(const VideoViewer& viewer, const VideoRecord& video) {
    if (viewer.ManagesVideos()) {
        return true;
    }
    if (viewer.personId.has_value() && *viewer.personId == video.ownerPersonId) {
        return true;
    }
    if (video.status != DbSchema::kVideoStatusReady) {
        return false;
    }
    if (video.visibility == DbSchema::kVideoVisibilityPublic) {
        return true;
    }
    if (video.visibility == DbSchema::kVideoVisibilitySignedIn) {
        return viewer.personId.has_value();
    }
    if (video.visibility == DbSchema::kVideoVisibilityPermission) {
        return viewer.personId.has_value()
            && std::any_of(video.permissionIds.begin(), video.permissionIds.end(),
                   [&](int64_t id) { return viewer.permissionIds.count(id) != 0; });
    }
    return false;
}

bool VideoAccessPolicy::CanViewThroughShareLink(const VideoRecord& video) {
    return video.status == DbSchema::kVideoStatusReady
        && video.visibility != DbSchema::kVideoVisibilityPrivate;
}

}  // namespace Video
