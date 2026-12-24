#include "live_sessions.h"

#include <string>

#include "db_schema/permissions.h"
#include "db_schema/video_sources.h"
#include "db_schema/videos.h"

namespace DbSchema {

	void MakeLiveSessionsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kLiveSessionsTable);
		databaseInfo.AddColumnPrimaryKey(
			kLiveSessionsTable, kLiveSessionsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kLiveSessionsTable, kLiveSessionsTitle, DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsDescription, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnSimple(
			kLiveSessionsTable, kLiveSessionsScheduledStartAt, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsStatus, DB_TYPE_STRING,
			"'" + std::string(kLiveStatusScheduled) + "'");
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsProvider, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsBroadcastId, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsVisibility, DB_TYPE_STRING,
			"'" + std::string(kVideoVisibilityPrivate) + "'");
		databaseInfo.AddColumnNullable(
			kLiveSessionsTable, kLiveSessionsVideoId, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNullable(
			kLiveSessionsTable, kLiveSessionsStartedAt, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNullable(
			kLiveSessionsTable, kLiveSessionsEndedAt, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsCreatedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSessionsTable, kLiveSessionsUpdatedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		databaseInfo.AddCheckConstraint(
			kLiveSessionsTable, "live_sessions_status_check",
			std::string(kLiveSessionsStatus) + " IN ('" + std::string(kLiveStatusScheduled)
				+ "', '" + std::string(kLiveStatusLive)
				+ "', '" + std::string(kLiveStatusEnded)
				+ "', '" + std::string(kLiveStatusCancelled) + "')");
		databaseInfo.AddCheckConstraint(
			kLiveSessionsTable, "live_sessions_provider_check",
			std::string(kLiveSessionsProvider) + " IN ('', '"
				+ std::string(kVideoProviderYouTube) + "')");
		databaseInfo.AddCheckConstraint(
			kLiveSessionsTable, "live_sessions_visibility_check",
			std::string(kLiveSessionsVisibility) + " IN ('" + std::string(kVideoVisibilityPrivate)
				+ "', '" + std::string(kVideoVisibilityLink)
				+ "', '" + std::string(kVideoVisibilitySignedIn)
				+ "', '" + std::string(kVideoVisibilityPermission)
				+ "', '" + std::string(kVideoVisibilityPublic) + "')");
	}

	void MakeLiveSessionPermissionsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kLiveSessionPermissionsTable);
		databaseInfo.AddColumnPrimaryKey(
			kLiveSessionPermissionsTable, kLiveSessionPermissionsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kLiveSessionsTable, kLiveSessionsId,
			kLiveSessionPermissionsTable, kLiveSessionPermissionsSessionId);
		databaseInfo.AddColumnForeignKeyRef(
			kPermissionsTable, kPermissionsId,
			kLiveSessionPermissionsTable, kLiveSessionPermissionsPermissionId);
		databaseInfo.AddUniqueConstraint(
			kLiveSessionPermissionsTable,
			kLiveSessionPermissionsSessionId, kLiveSessionPermissionsPermissionId);
	}

}  // namespace DbSchema
