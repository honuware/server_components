#include "person_external_logins.h"

#include "people.h"

namespace DbSchema {

	void MakePersonExternalLoginsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kPersonExternalLoginsTable);
		databaseInfo.AddColumnPrimaryKey(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsId,
			DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable,
			kPeopleId,
			kPersonExternalLoginsTable,
			kPersonExternalLoginsPersonId);
		databaseInfo.AddColumnSimple(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsProvider,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsSubject,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsEmail,
			DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsLinkedUs,
			DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnNotNullableWithDefault(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsLastUsedUs,
			DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		// A provider's account belongs to one person.
		databaseInfo.AddUniqueConstraint(
			kPersonExternalLoginsTable,
			kPersonExternalLoginsProvider,
			kPersonExternalLoginsSubject);
	}

}  // namespace DbSchema
