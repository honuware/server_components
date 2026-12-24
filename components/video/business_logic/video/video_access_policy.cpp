#include "business_logic/video/video_access_policy.h"

#include <string>
#include <vector>

#include "business_logic/video/access_rule.h"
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
    return MayWatch(viewer, {
        video.ownerPersonId,
        video.status == DbSchema::kVideoStatusReady,
        video.visibility,
        video.permissionIds,
    });
}

bool VideoAccessPolicy::CanViewThroughShareLink(const VideoRecord& video) {
    return video.status == DbSchema::kVideoStatusReady
        && video.visibility != DbSchema::kVideoVisibilityPrivate;
}

}  // namespace Video
