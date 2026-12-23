#pragma once

#include <cstdint>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

// Which permissions a person holds, for deciding what they may watch.
//
// A seam, because an app can have more ways to hold a permission than roles: a
// studio's paid membership grants some, for example, and only the app knows
// about memberships. An app registers its own with
// webApp.SetService<Video::EffectivePermissionsProvider>(...); without one the
// routes use RolePermissionsProvider.
class EffectivePermissionsProvider {
public:
    virtual ~EffectivePermissionsProvider() = default;

    // The IDs, in any order and possibly repeated.
    virtual std::vector<int64_t> GetEffectivePermissionIds(
        Transaction& transaction, DatabaseHelper databaseHelper, int64_t personId) const = 0;
};

// The default: the permissions of the person's roles.
class RolePermissionsProvider : public EffectivePermissionsProvider {
public:
    std::vector<int64_t> GetEffectivePermissionIds(
        Transaction& transaction, DatabaseHelper databaseHelper, int64_t personId) const override;
};

}  // namespace Video
