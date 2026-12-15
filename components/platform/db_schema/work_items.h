#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// H14 (CommunityFinder EV6, its OQ10): the framework's small work queue.
	// One row per piece of work in flight, such as one feed source's import.
	// A run adds its row in a short transaction, does its slow part (the
	// network) with no transaction open, and removes the row in the short
	// transaction that writes its results. Business_logic/work_queue/WorkQueue
	// is the only thing that reads or writes it.
	inline constexpr std::string_view kWorkItemsTable = "work_items";
	inline constexpr std::string_view kWorkItemsId = "id";
	// What sort of work, such as "feed_import". Chosen by the caller.
	inline constexpr std::string_view kWorkItemsKind = "kind";
	// Which one, such as a source id. One item per (kind, item_key) at a time.
	inline constexpr std::string_view kWorkItemsItemKey = "item_key";
	// The copy of its inputs the run works from (JSON, by convention).
	inline constexpr std::string_view kWorkItemsPayload = "payload";
	// Starts at 1 and goes up by one each time a later run takes the item
	// over, so a run whose item was taken over can't finish it.
	inline constexpr std::string_view kWorkItemsSequenceId = "sequence_id";
	inline constexpr std::string_view kWorkItemsStatus = "status";
	inline constexpr std::string_view kWorkItemsCreatedUs = "created_us";
	inline constexpr std::string_view kWorkItemsDeadlineUs = "deadline_us";

	inline constexpr std::string_view kWorkItemsStatusRunning = "running";
	inline constexpr std::string_view kWorkItemsStatusCancelled = "cancelled";
	inline constexpr std::string_view kWorkItemsStatusCheck = "work_items_status_check";

	void MakeWorkItemsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
