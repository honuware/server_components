#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 2: how many messages each person sent on each studio day, which
// the per-person limits count (db_schema/assistant_tables.h). Days and months
// are calendar date tokens (util/date_time_util.h).
class AssistantPersonUsageDaily {
public:
    explicit AssistantPersonUsageDaily(DatabaseHelper databaseHelper);
    AssistantPersonUsageDaily(const AssistantPersonUsageDaily&) = default;
    AssistantPersonUsageDaily& operator=(const AssistantPersonUsageDaily&) = default;
    ~AssistantPersonUsageDaily() = default;

    // Counts one message.
    void AddMessage(
        Transaction& transaction, int64_t personId, int64_t dayDateUs, std::string_view tier);

    // Takes back one that AddMessage counted, never below nothing.
    void RemoveMessage(
        Transaction& transaction, int64_t personId, int64_t dayDateUs, std::string_view tier);

    // What the person has sent on dayDateUs, and in the month from monthDateUs
    // to that day, whichever tier they sent it as.
    struct Counts {
        int64_t day = 0;
        int64_t month = 0;
    };
    Counts GetCounts(
        Transaction& transaction, int64_t personId, int64_t dayDateUs, int64_t monthDateUs) const;

    // Deletes the counts of every day before beforeDateUs. Returns how many rows.
    int64_t DeleteBefore(Transaction& transaction, int64_t beforeDateUs);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
