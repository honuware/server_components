#include "video_share_links.h"

#include "db_schema/people.h"
#include "db_schema/videos.h"

namespace DbSchema {

	void MakeVideoShareLinksTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoShareLinksTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoShareLinksTable, kVideoShareLinksId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoShareLinksTable, kVideoShareLinksVideoId);
		// A table constraint, not AddColumnUnique: that one leaves NOT NULL off.
		databaseInfo.AddColumnSimple(
			kVideoShareLinksTable, kVideoShareLinksTokenHash, DB_TYPE_STRING);
		databaseInfo.AddUniqueConstraint(
			kVideoShareLinksTable, kVideoShareLinksTokenHash);
		databaseInfo.AddColumnNullable(
			kVideoShareLinksTable, kVideoShareLinksExpiresAt, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNullable(
			kVideoShareLinksTable, kVideoShareLinksRevokedAt, DB_TYPE_BIGINT);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId,
			kVideoShareLinksTable, kVideoShareLinksCreatedByPersonId);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoShareLinksTable, kVideoShareLinksCreatedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
	}

	void CreateVideoShareLinksIndexes(Transaction& transaction) {
		transaction.RunSqlStatement(
			"CREATE INDEX IF NOT EXISTS video_share_links_video_id_idx "
			"ON video_share_links (video_id)");
	}

}  // namespace DbSchema
