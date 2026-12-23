#include "video_access_permissions.h"

#include "db_schema/permissions.h"
#include "db_schema/videos.h"

namespace DbSchema {

	void MakeVideoAccessPermissionsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoAccessPermissionsTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoAccessPermissionsTable, kVideoAccessPermissionsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId,
			kVideoAccessPermissionsTable, kVideoAccessPermissionsVideoId);
		databaseInfo.AddColumnForeignKeyRef(
			kPermissionsTable, kPermissionsId,
			kVideoAccessPermissionsTable, kVideoAccessPermissionsPermissionId);
		// Also the index the list and the access check look rows up by.
		databaseInfo.AddUniqueConstraint(
			kVideoAccessPermissionsTable,
			kVideoAccessPermissionsVideoId,
			kVideoAccessPermissionsPermissionId);
	}

}  // namespace DbSchema
