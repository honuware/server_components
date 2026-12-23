#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// What to add to a month's totals.
struct AssistantUsage {
    int64_t conversations = 0;
    int64_t messages = 0;
    int64_t inputTokens = 0;
    int64_t outputTokens = 0;
    int64_t cacheReadTokens = 0;
    int64_t cacheWrite5mTokens = 0;
    int64_t cacheWrite1hTokens = 0;
    int64_t costMicros = 0;
    int64_t refusals = 0;
};

// Helpdesk Phase 2: the assistant's totals per studio month and tier
// (db_schema/assistant_tables.h). A month is the calendar date token of its 1st.
class AssistantUsageMonthly {
public:
    explicit AssistantUsageMonthly(DatabaseHelper databaseHelper);
    AssistantUsageMonthly(const AssistantUsageMonthly&) = default;
    AssistantUsageMonthly& operator=(const AssistantUsageMonthly&) = default;
    ~AssistantUsageMonthly() = default;

    // Adds to the month's row for the tier, which it makes if there is none.
    void Add(
        Transaction& transaction, int64_t monthDateUs, std::string_view tier,
        const AssistantUsage& usage);

    // Empty when the tier has done nothing that month.
    KeyValueTable GetMonth(Transaction& transaction, int64_t monthDateUs, std::string_view tier) const;

    // The messages one tier has sent this month.
    int64_t GetMessages(Transaction& transaction, int64_t monthDateUs, std::string_view tier) const;

    // Over every tier: the messages sent, what the month has cost, and the largest budget each
    // budget alert was sent for (0: not sent).
    struct StudioMonth {
        int64_t messages = 0;
        int64_t costMicros = 0;
        int64_t budgetAlert80Cents = 0;
        int64_t budgetAlert100Cents = 0;
    };
    StudioMonth GetStudioMonth(Transaction& transaction, int64_t monthDateUs) const;

    // Records an alert as sent for this budget or group total: `alertColumn` is
    // one of kAssistantUsageMonthlyBudgetAlert* or ...GroupAlert*. The tier's row
    // must exist.
    void SetAlertSent(
        Transaction& transaction, int64_t monthDateUs, std::string_view tier,
        std::string_view alertColumn, int64_t amount);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
