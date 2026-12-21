#include "external_login_codes.h"

namespace DbSchema {

	void MakeExternalLoginCodesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kExternalLoginCodesTable);
		databaseInfo.AddColumnPrimaryKey(
			kExternalLoginCodesTable,
			kExternalLoginCodesId,
			DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnUnique(
			kExternalLoginCodesTable,
			kExternalLoginCodesCodeHash,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kExternalLoginCodesTable,
			kExternalLoginCodesProvider,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kExternalLoginCodesTable,
			kExternalLoginCodesSubject,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kExternalLoginCodesTable,
			kExternalLoginCodesEmail,
			DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kExternalLoginCodesTable,
			kExternalLoginCodesEmailVerified,
			DB_TYPE_BOOL,
			kDatabaseInfoDefaultFalse);
		databaseInfo.AddColumnNotNullableWithDefault(
			kExternalLoginCodesTable,
			kExternalLoginCodesFirstName,
			DB_TYPE_STRING,
			"''");
		databaseInfo.AddColumnNotNullableWithDefault(
			kExternalLoginCodesTable,
			kExternalLoginCodesLastName,
			DB_TYPE_STRING,
			"''");
		databaseInfo.AddColumnSimple(
			kExternalLoginCodesTable,
			kExternalLoginCodesSiteKey,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kExternalLoginCodesTable,
			kExternalLoginCodesExpiresUs,
			DB_TYPE_BIGINT);
		databaseInfo.AddColumnNullable(
			kExternalLoginCodesTable,
			kExternalLoginCodesUsedUs,
			DB_TYPE_BIGINT);
		databaseInfo.AddColumnNotNullableWithDefault(
			kExternalLoginCodesTable,
			kExternalLoginCodesCreatedUs,
			DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
	}

}  // namespace DbSchema
