#include "person_merges.h"

namespace DbSchema {

	void MakePersonMergesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kPersonMergesTable);
		databaseInfo.AddColumnPrimaryKey(
			kPersonMergesTable,
			kPersonMergesId,
			DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kPersonMergesTable,
			kPersonMergesKeptPersonId,
			DB_TYPE_BIGINT);
		databaseInfo.AddColumnSimple(
			kPersonMergesTable,
			kPersonMergesDuplicatePersonId,
			DB_TYPE_BIGINT);
		databaseInfo.AddColumnSimple(
			kPersonMergesTable,
			kPersonMergesDuplicateEmail,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kPersonMergesTable,
			kPersonMergesDuplicateFirstName,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kPersonMergesTable,
			kPersonMergesDuplicateLastName,
			DB_TYPE_STRING);
		databaseInfo.AddColumnNullable(
			kPersonMergesTable,
			kPersonMergesMergedByPersonId,
			DB_TYPE_BIGINT);
		databaseInfo.AddColumnNotNullableWithDefault(
			kPersonMergesTable,
			kPersonMergesMergedAt,
			DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnSimple(
			kPersonMergesTable,
			kPersonMergesCountsJson,
			DB_TYPE_STRING);
		// An account is merged away once: what lets "was this one merged?" be
		// answered with one row.
		databaseInfo.AddUniqueConstraint(
			kPersonMergesTable,
			kPersonMergesDuplicatePersonId);
	}

}  // namespace DbSchema
