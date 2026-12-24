#include "video_library.h"

#include <string>

#include "db_schema/people.h"
#include "db_schema/videos.h"

namespace DbSchema {

	void MakeVideoCategoriesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoCategoriesTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoCategoriesTable, kVideoCategoriesId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kVideoCategoriesTable, kVideoCategoriesName, DB_TYPE_CITEXT);
		databaseInfo.AddUniqueConstraint(kVideoCategoriesTable, kVideoCategoriesName);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoCategoriesTable, kVideoCategoriesSortOrder, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultZero);
		databaseInfo.AddCheckConstraint(
			kVideoCategoriesTable, "video_categories_name_check",
			"name = btrim(name) AND name <> ''");
	}

	void MakeVideoInstructorsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoInstructorsTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoInstructorsTable, kVideoInstructorsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoInstructorsTable, kVideoInstructorsVideoId);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId, kVideoInstructorsTable, kVideoInstructorsPersonId);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoInstructorsTable, kVideoInstructorsSortOrder, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultZero);
		databaseInfo.AddUniqueConstraint(
			kVideoInstructorsTable, kVideoInstructorsVideoId, kVideoInstructorsPersonId);
	}

	void MakeVideoTagsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoTagsTable);
		databaseInfo.AddColumnPrimaryKey(kVideoTagsTable, kVideoTagsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(kVideoTagsTable, kVideoTagsName, DB_TYPE_CITEXT);
		databaseInfo.AddUniqueConstraint(kVideoTagsTable, kVideoTagsName);
		// With the unique constraint, " Rope" can't sit beside "rope".
		databaseInfo.AddCheckConstraint(
			kVideoTagsTable, "video_tags_name_check", "name = btrim(name) AND name <> ''");
	}

	void MakeVideoTagAssignmentsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoTagAssignmentsTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoTagAssignmentsTable, kVideoTagAssignmentsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoTagAssignmentsTable, kVideoTagAssignmentsVideoId);
		databaseInfo.AddColumnForeignKeyRef(
			kVideoTagsTable, kVideoTagsId, kVideoTagAssignmentsTable, kVideoTagAssignmentsTagId);
		databaseInfo.AddColumnNullable(
			kVideoTagAssignmentsTable, kVideoTagAssignmentsPosition, DB_TYPE_BIGINT);
		databaseInfo.AddUniqueConstraint(
			kVideoTagAssignmentsTable, kVideoTagAssignmentsVideoId, kVideoTagAssignmentsTagId);
	}

	void MakeVideoWatchesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoWatchesTable);
		databaseInfo.AddColumnPrimaryKey(kVideoWatchesTable, kVideoWatchesId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId, kVideoWatchesTable, kVideoWatchesPersonId);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoWatchesTable, kVideoWatchesVideoId);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoWatchesTable, kVideoWatchesPositionMs, DB_TYPE_BIGINT, kDatabaseInfoDefaultZero);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoWatchesTable, kVideoWatchesLastWatchedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnNullable(
			kVideoWatchesTable, kVideoWatchesFinishedAt, DB_TYPE_BIGINT);
		// The person first: a merge of two accounts finds the pair by it, and so
		// does everything a person asks about their own watching.
		databaseInfo.AddUniqueConstraint(
			kVideoWatchesTable, kVideoWatchesPersonId, kVideoWatchesVideoId);
		databaseInfo.AddCheckConstraint(
			kVideoWatchesTable, "video_watches_position_ms_check",
			std::string(kVideoWatchesPositionMs) + " >= 0");
	}

	void MakeVideoSavesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoSavesTable);
		databaseInfo.AddColumnPrimaryKey(kVideoSavesTable, kVideoSavesId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId, kVideoSavesTable, kVideoSavesPersonId);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoSavesTable, kVideoSavesVideoId);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoSavesTable, kVideoSavesCreatedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		databaseInfo.AddUniqueConstraint(
			kVideoSavesTable, kVideoSavesPersonId, kVideoSavesVideoId);
	}

	void MakeVideoSavedViewsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoSavedViewsTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoSavedViewsTable, kVideoSavedViewsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId, kVideoSavedViewsTable, kVideoSavedViewsPersonId);
		databaseInfo.AddColumnSimple(
			kVideoSavedViewsTable, kVideoSavedViewsName, DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kVideoSavedViewsTable, kVideoSavedViewsStack, DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoSavedViewsTable, kVideoSavedViewsCreatedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddUniqueConstraint(
			kVideoSavedViewsTable, kVideoSavedViewsPersonId, kVideoSavedViewsName);
	}

	void CreateVideoLibraryIndexes(Transaction& transaction) {
		for (const char* sql : {
				 "CREATE INDEX IF NOT EXISTS video_instructors_person_id_index "
				 "ON video_instructors (person_id)",
				 "CREATE INDEX IF NOT EXISTS video_tag_assignments_tag_id_index "
				 "ON video_tag_assignments (tag_id, position)",
				 "CREATE INDEX IF NOT EXISTS videos_category_id_index ON videos (category_id)",
				 "CREATE INDEX IF NOT EXISTS video_watches_video_id_index ON video_watches (video_id)",
				 "CREATE INDEX IF NOT EXISTS video_saves_video_id_index ON video_saves (video_id)" }) {
			transaction.RunSqlStatement(sql);
		}
	}

}  // namespace DbSchema
