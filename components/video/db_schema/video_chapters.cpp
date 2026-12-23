#include "video_chapters.h"

#include <string>

#include "db_schema/videos.h"

namespace DbSchema {

	void MakeChapterKindsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kChapterKindsTable);
		databaseInfo.AddColumnPrimaryKey(
			kChapterKindsTable, kChapterKindsId, DB_TYPE_BIGSERIAL);
		// CITEXT, so "demo" and "Demo" are one kind.
		databaseInfo.AddColumnSimple(
			kChapterKindsTable, kChapterKindsName, DB_TYPE_CITEXT);
		databaseInfo.AddUniqueConstraint(kChapterKindsTable, kChapterKindsName);
		databaseInfo.AddColumnNotNullableWithDefault(
			kChapterKindsTable, kChapterKindsIcon, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnNotNullableWithDefault(
			kChapterKindsTable, kChapterKindsSortOrder, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultZero);
	}

	void MakeVideoChaptersTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoChaptersTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoChaptersTable, kVideoChaptersId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoChaptersTable, kVideoChaptersVideoId);
		databaseInfo.AddColumnSimple(
			kVideoChaptersTable, kVideoChaptersStartMs, DB_TYPE_BIGINT);
		databaseInfo.AddColumnSimple(
			kVideoChaptersTable, kVideoChaptersTitle, DB_TYPE_STRING);
		databaseInfo.AddColumnForeignKeyRefNullable(
			kChapterKindsTable, kChapterKindsId, kVideoChaptersTable, kVideoChaptersKindId);
		databaseInfo.AddUniqueConstraint(
			kVideoChaptersTable, kVideoChaptersVideoId, kVideoChaptersStartMs);
		databaseInfo.AddCheckConstraint(
			kVideoChaptersTable, "video_chapters_start_ms_check",
			std::string(kVideoChaptersStartMs) + " >= 0");
	}

}  // namespace DbSchema
