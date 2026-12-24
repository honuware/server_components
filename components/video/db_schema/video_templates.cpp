#include "video_templates.h"

#include <string>

namespace DbSchema {

	void MakeVideoTemplatesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoTemplatesTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoTemplatesTable, kVideoTemplatesId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kVideoTemplatesTable, kVideoTemplatesName, DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kVideoTemplatesTable, kVideoTemplatesKind, DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kVideoTemplatesTable, kVideoTemplatesDesign, DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoTemplatesTable, kVideoTemplatesIsDefault, DB_TYPE_BOOL,
			kDatabaseInfoDefaultFalse);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoTemplatesTable, kVideoTemplatesAssets, DB_TYPE_STRING, "'[]'");
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoTemplatesTable, kVideoTemplatesCreatedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoTemplatesTable, kVideoTemplatesUpdatedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddCheckConstraint(
			kVideoTemplatesTable, "video_templates_kind_check",
			std::string(kVideoTemplatesKind) + " IN ('" + std::string(kVideoTemplateKindIntro)
				+ "', '" + std::string(kVideoTemplateKindOutro)
				+ "', '" + std::string(kVideoTemplateKindLowerThird)
				+ "', '" + std::string(kVideoTemplateKindCallout)
				+ "', '" + std::string(kVideoTemplateKindSectionTitle) + "')");
	}

	void CreateVideoTemplatesIndexes(Transaction& transaction) {
		transaction.RunSqlStatement(
			"CREATE UNIQUE INDEX IF NOT EXISTS video_templates_one_default_idx "
			"ON video_templates (kind) WHERE is_default");
	}

}  // namespace DbSchema
