#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// H14: typed SQL over the work_items table. Business_logic's WorkQueue is its
// caller and holds the rules; these methods are the single statements it runs.
// Every time comparison uses the database's clock (now_us()).
class WorkItems {
public:
    explicit WorkItems(DatabaseHelper databaseHelper);
    WorkItems(const WorkItems&) = default;
    WorkItems& operator=(const WorkItems&) = default;
    ~WorkItems() = default;

    // Adds a running item with sequence id 1 and a deadline of now + timeoutUs.
    // If (kind, itemKey) already has an item, takes it over instead -- new
    // payload, sequence id + 1, running, new start and deadline -- but only
    // when that item is past its deadline or cancelled. Returns the row, or an
    // empty table when a live item holds the key.
    KeyValueTable StartOrTakeOver(
        Transaction& transaction,
        std::string_view kind,
        std::string_view itemKey,
        std::string_view payload,
        int64_t timeoutUs);

    // Deletes the item only while it is still the one with this sequence id,
    // running and inside its deadline. True when it did.
    bool DeleteIfCurrent(Transaction& transaction, int64_t id, int64_t sequenceId);

    // Marks the item cancelled. True when the item exists.
    bool SetCancelled(Transaction& transaction, int64_t id);

    // Deletes every item whose deadline is before currentTimeUs. Returns how
    // many.
    int64_t DeleteExpired(Transaction& transaction, int64_t currentTimeUs);

    KeyValueTable GetWorkItem(Transaction& transaction, int64_t id) const;

    // The items of one kind, oldest first (created_us, then id).
    KeyValueTableArray GetWorkItemsByKind(Transaction& transaction, std::string_view kind) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
