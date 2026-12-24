#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 12: how many messages visitors sent on each studio day, by
// their cookie and by their network address (db_schema/assistant_tables.h).
// `countedBy` is one of the kAssistantVisitorUsageDailyBy* constants. A day is a
// calendar date token, and a month the token of its 1st.
class AssistantVisitorUsageDaily {
public:
    explicit AssistantVisitorUsageDaily(DatabaseHelper databaseHelper);
    AssistantVisitorUsageDaily(const AssistantVisitorUsageDaily&) = default;
    AssistantVisitorUsageDaily& operator=(const AssistantVisitorUsageDaily&) = default;
    ~AssistantVisitorUsageDaily() = default;

    void AddMessage(
        Transaction& transaction, std::string_view countedBy, std::string_view key,
        int64_t dayDateUs);

    // Takes back one AddMessage. Never goes below nothing.
    void RemoveMessage(
        Transaction& transaction, std::string_view countedBy, std::string_view key,
        int64_t dayDateUs);

    struct Counts {
        int64_t day = 0;
        int64_t month = 0;  // up to and including the day
    };
    Counts GetCounts(
        Transaction& transaction, std::string_view countedBy, std::string_view key,
        int64_t dayDateUs, int64_t monthDateUs) const;

    // Deletes the days before beforeDateUs. Returns how many rows.
    int64_t DeleteBefore(Transaction& transaction, int64_t beforeDateUs);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
