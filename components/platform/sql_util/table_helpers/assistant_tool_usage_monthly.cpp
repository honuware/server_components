#include "assistant_tool_usage_monthly.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAddCall =
    "INSERT INTO assistant_tool_usage_monthly AS t (month_date_us, tool_name, calls, refusals) "
    "VALUES ($1, $2, 1, $3) "
    "ON CONFLICT (month_date_us, tool_name) DO UPDATE SET "
    "calls = t.calls + 1, refusals = t.refusals + EXCLUDED.refusals";

}  // namespace

AssistantToolUsageMonthly::AssistantToolUsageMonthly(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

void AssistantToolUsageMonthly::AddCall(
    Transaction& transaction, int64_t monthDateUs, std::string_view toolName, bool refused) {
    transaction.RunSqlStatement(
        kSqlAddCall, StringFromInt(monthDateUs), toolName, refused ? "1" : "0");
}

KeyValueTableArray AssistantToolUsageMonthly::GetMonth(
    Transaction& transaction, int64_t monthDateUs) const {
    return DbCrud::GetRowsByValuesWithOrderBy(
        transaction, databaseHelper_, DbSchema::kAssistantToolUsageMonthlyTable,
        { { std::string(DbSchema::kAssistantToolUsageMonthlyMonthDateUs), StringFromInt(monthDateUs) } },
        DbSchema::kAssistantToolUsageMonthlyId, /*asc=*/true);
}

}  // namespace TableHelpers
