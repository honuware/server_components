#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 2: how often each tool was used in a studio month
// (db_schema/assistant_tables.h).
class AssistantToolUsageMonthly {
public:
    explicit AssistantToolUsageMonthly(DatabaseHelper databaseHelper);
    AssistantToolUsageMonthly(const AssistantToolUsageMonthly&) = default;
    AssistantToolUsageMonthly& operator=(const AssistantToolUsageMonthly&) = default;
    ~AssistantToolUsageMonthly() = default;

    // Counts one call, refused or not, in the month's row for the tool.
    void AddCall(
        Transaction& transaction, int64_t monthDateUs, std::string_view toolName, bool refused);

    // A row per tool used that month, in no order.
    KeyValueTableArray GetMonth(Transaction& transaction, int64_t monthDateUs) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
