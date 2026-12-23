#include "business_logic/video/effective_permissions_provider.h"

#include <string>

#include "util/types.h"

namespace Video {

std::vector<int64_t> RolePermissionsProvider::GetEffectivePermissionIds(
    Transaction& transaction, DatabaseHelper, int64_t personId) const {
    // One query whatever the number of roles: this runs on every video request.
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT DISTINCT rp.permission_id FROM role_assignments ra "
        "JOIN role_permissions rp ON rp.role_id = ra.role_id "
        "WHERE ra.person_id = $1::bigint",
        StringFromInt(personId));
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : rows) {
        ids.push_back(std::stoll(row.at("permission_id")));
    }
    return ids;
}

}  // namespace Video
