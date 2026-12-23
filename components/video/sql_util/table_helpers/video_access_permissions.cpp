#include "sql_util/table_helpers/video_access_permissions.h"

#include <set>
#include <string>

#include "db_schema/video_access_permissions.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

VideoAccessPermissions::VideoAccessPermissions(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t VideoAccessPermissions::AddPermission(
    Transaction& transaction, int64_t videoId, int64_t permissionId) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kVideoAccessPermissionsTable, {
            { std::string(DbSchema::kVideoAccessPermissionsVideoId), StringFromInt(videoId) },
            { std::string(DbSchema::kVideoAccessPermissionsPermissionId), StringFromInt(permissionId) },
        });
}

KeyValueTable VideoAccessPermissions::GetById(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kVideoAccessPermissionsTable,
        DbSchema::kVideoAccessPermissionsId, StringFromInt(id));
}

KeyValueTableArray VideoAccessPermissions::ListForVideo(
    Transaction& transaction, int64_t videoId) const {
    return DbCrud::GetRowsByValuesWithOrderBy(
        transaction, databaseHelper_, DbSchema::kVideoAccessPermissionsTable,
        { { std::string(DbSchema::kVideoAccessPermissionsVideoId), StringFromInt(videoId) } },
        DbSchema::kVideoAccessPermissionsId, /*asc=*/true);
}

KeyValueTableArray VideoAccessPermissions::ListAll(Transaction& transaction) const {
    return DbCrud::GetTableRows(
        transaction, databaseHelper_, DbSchema::kVideoAccessPermissionsTable);
}

void VideoAccessPermissions::Replace(
    Transaction& transaction, int64_t videoId, const std::vector<int64_t>& permissionIds) {
    transaction.RunSqlStatement(
        "DELETE FROM video_access_permissions WHERE video_id = $1::bigint",
        StringFromInt(videoId));
    for (int64_t permissionId : std::set<int64_t>(permissionIds.begin(), permissionIds.end())) {
        AddPermission(transaction, videoId, permissionId);
    }
}

bool VideoAccessPermissions::DeletePermission(
    Transaction& transaction, int64_t videoId, int64_t permissionId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_access_permissions "
        "WHERE video_id = $1::bigint AND permission_id = $2::bigint RETURNING id",
        StringFromInt(videoId), StringFromInt(permissionId)).empty();
}

}  // namespace TableHelpers
