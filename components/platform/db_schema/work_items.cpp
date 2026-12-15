#include "work_items.h"

#include <string>

namespace DbSchema {

	void MakeWorkItemsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kWorkItemsTable);
		databaseInfo.AddColumnPrimaryKey(
			kWorkItemsTable,
			kWorkItemsId,
			DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kWorkItemsTable,
			kWorkItemsKind,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kWorkItemsTable,
			kWorkItemsItemKey,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kWorkItemsTable,
			kWorkItemsPayload,
			DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kWorkItemsTable,
			kWorkItemsSequenceId,
			DB_TYPE_BIGINT);
		databaseInfo.AddColumnSimple(
			kWorkItemsTable,
			kWorkItemsStatus,
			DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kWorkItemsTable,
			kWorkItemsCreatedUs,
			DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnSimple(
			kWorkItemsTable,
			kWorkItemsDeadlineUs,
			DB_TYPE_BIGINT);
		// One live item per key: what makes "already running" answerable, and
		// what WorkQueue::Start's INSERT ... ON CONFLICT relies on.
		databaseInfo.AddUniqueConstraint(
			kWorkItemsTable,
			kWorkItemsKind,
			kWorkItemsItemKey);
		databaseInfo.AddCheckConstraint(
			kWorkItemsTable,
			kWorkItemsStatusCheck,
			std::string(kWorkItemsStatus) + " IN ('" + std::string(kWorkItemsStatusRunning) +
				"', '" + std::string(kWorkItemsStatusCancelled) + "')");
	}

}  // namespace DbSchema
