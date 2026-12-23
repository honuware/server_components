#include "video_sources.h"

#include <string>

#include "db_schema/videos.h"

namespace DbSchema {

	void MakeVideoSourcesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoSourcesTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoSourcesTable, kVideoSourcesId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoSourcesTable, kVideoSourcesVideoId);
		databaseInfo.AddColumnSimple(
			kVideoSourcesTable, kVideoSourcesProvider, DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kVideoSourcesTable, kVideoSourcesExternalRef, DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoSourcesTable, kVideoSourcesMimeType, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoSourcesTable, kVideoSourcesIsPrimary, DB_TYPE_BOOL,
			kDatabaseInfoDefaultFalse);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoSourcesTable, kVideoSourcesCreatedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddCheckConstraint(
			kVideoSourcesTable, "video_sources_provider_check",
			std::string(kVideoSourcesProvider) + " IN ('" + std::string(kVideoProviderYouTube)
				+ "', '" + std::string(kVideoProviderFile)
				+ "', '" + std::string(kVideoProviderHls) + "')");
	}

	void CreateVideoSourcesIndexes(Transaction& transaction) {
		transaction.RunSqlStatement(
			"CREATE UNIQUE INDEX IF NOT EXISTS video_sources_one_primary_idx "
			"ON video_sources (video_id) WHERE is_primary");
		transaction.RunSqlStatement(
			"CREATE INDEX IF NOT EXISTS video_sources_video_id_idx "
			"ON video_sources (video_id)");
	}

}  // namespace DbSchema
