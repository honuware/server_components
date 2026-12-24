#include "videos.h"

#include <string>

#include "db_schema/people.h"
#include "db_schema/video_library.h"

namespace DbSchema {

	void MakeVideosTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideosTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideosTable, kVideosId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kVideosTable, kVideosTitle, DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideosTable, kVideosDescription, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId, kVideosTable, kVideosOwnerPersonId);
		// The most private choices are the defaults, so a row added without
		// them (the raw table editor) is shown to nobody.
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideosTable, kVideosStatus, DB_TYPE_STRING,
			"'" + std::string(kVideoStatusDraft) + "'");
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideosTable, kVideosVisibility, DB_TYPE_STRING,
			"'" + std::string(kVideoVisibilityPrivate) + "'");
		databaseInfo.AddColumnNullable(
			kVideosTable, kVideosDurationMs, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideosTable, kVideosCreatedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideosTable, kVideosUpdatedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		// Video::VideoLibraryService refuses to delete a category in use: the
		// foreign key alone would delete its videos.
		databaseInfo.AddColumnForeignKeyRefNullable(
			kVideoCategoriesTable, kVideoCategoriesId, kVideosTable, kVideosCategoryId);
		databaseInfo.AddColumnNullable(kVideosTable, kVideosAddedAt, DB_TYPE_BIGINT);
		databaseInfo.AddCheckConstraint(
			kVideosTable, "videos_status_check",
			std::string(kVideosStatus) + " IN ('" + std::string(kVideoStatusDraft)
				+ "', '" + std::string(kVideoStatusReady)
				+ "', '" + std::string(kVideoStatusArchived) + "')");
		databaseInfo.AddCheckConstraint(
			kVideosTable, "videos_visibility_check",
			std::string(kVideosVisibility) + " IN ('" + std::string(kVideoVisibilityPrivate)
				+ "', '" + std::string(kVideoVisibilityLink)
				+ "', '" + std::string(kVideoVisibilitySignedIn)
				+ "', '" + std::string(kVideoVisibilityPermission)
				+ "', '" + std::string(kVideoVisibilityPublic) + "')");
		databaseInfo.AddCheckConstraint(
			kVideosTable, "videos_duration_ms_check",
			std::string(kVideosDurationMs) + " >= 0");
	}

}  // namespace DbSchema
