#include "assistant_usage_monthly.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAdd =
    "INSERT INTO assistant_usage_monthly AS u (month_date_us, tier, conversations, messages, "
    "input_tokens, output_tokens, cache_read_tokens, cache_write_5m_tokens, "
    "cache_write_1h_tokens, cost_micros, refusals) "
    "VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11) "
    "ON CONFLICT (month_date_us, tier) DO UPDATE SET "
    "conversations = u.conversations + EXCLUDED.conversations, "
    "messages = u.messages + EXCLUDED.messages, "
    "input_tokens = u.input_tokens + EXCLUDED.input_tokens, "
    "output_tokens = u.output_tokens + EXCLUDED.output_tokens, "
    "cache_read_tokens = u.cache_read_tokens + EXCLUDED.cache_read_tokens, "
    "cache_write_5m_tokens = u.cache_write_5m_tokens + EXCLUDED.cache_write_5m_tokens, "
    "cache_write_1h_tokens = u.cache_write_1h_tokens + EXCLUDED.cache_write_1h_tokens, "
    "cost_micros = u.cost_micros + EXCLUDED.cost_micros, "
    "refusals = u.refusals + EXCLUDED.refusals";

constexpr std::string_view kSqlGetStudioMonth =
    "SELECT COALESCE(SUM(messages), 0)::bigint AS messages, "
    "COALESCE(SUM(cost_micros), 0)::bigint AS cost_micros, "
    "COALESCE(MAX(budget_alert_80_cents), 0) AS budget_alert_80_cents, "
    "COALESCE(MAX(budget_alert_100_cents), 0) AS budget_alert_100_cents "
    "FROM assistant_usage_monthly WHERE month_date_us = $1";

int64_t Number(const KeyValueTable& row, std::string_view column) {
    return std::stoll(row.at(std::string(column)));
}

}  // namespace

AssistantUsageMonthly::AssistantUsageMonthly(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

void AssistantUsageMonthly::Add(
    Transaction& transaction, int64_t monthDateUs, std::string_view tier,
    const AssistantUsage& usage) {
    transaction.RunSqlStatement(
        kSqlAdd, StringFromInt(monthDateUs), tier,
        StringFromInt(usage.conversations), StringFromInt(usage.messages),
        StringFromInt(usage.inputTokens), StringFromInt(usage.outputTokens),
        StringFromInt(usage.cacheReadTokens), StringFromInt(usage.cacheWrite5mTokens),
        StringFromInt(usage.cacheWrite1hTokens), StringFromInt(usage.costMicros),
        StringFromInt(usage.refusals));
}

KeyValueTable AssistantUsageMonthly::GetMonth(
    Transaction& transaction, int64_t monthDateUs, std::string_view tier) const {
    return DbCrud::LookupRowByValues(
        transaction, databaseHelper_, DbSchema::kAssistantUsageMonthlyTable,
        {
            { std::string(DbSchema::kAssistantUsageMonthlyMonthDateUs), StringFromInt(monthDateUs) },
            { std::string(DbSchema::kAssistantUsageMonthlyTier), std::string(tier) },
        });
}

int64_t AssistantUsageMonthly::GetMessages(
    Transaction& transaction, int64_t monthDateUs, std::string_view tier) const {
    const KeyValueTable row = GetMonth(transaction, monthDateUs, tier);
    return row.empty() ? 0 : Number(row, DbSchema::kAssistantUsageMonthlyMessages);
}

AssistantUsageMonthly::StudioMonth AssistantUsageMonthly::GetStudioMonth(
    Transaction& transaction, int64_t monthDateUs) const {
    const KeyValueTable row = transaction.RunSqlStatementReturningOneRow(
        kSqlGetStudioMonth, StringFromInt(monthDateUs));
    return StudioMonth{
        Number(row, DbSchema::kAssistantUsageMonthlyMessages),
        Number(row, DbSchema::kAssistantUsageMonthlyCostMicros),
        Number(row, DbSchema::kAssistantUsageMonthlyBudgetAlert80Cents),
        Number(row, DbSchema::kAssistantUsageMonthlyBudgetAlert100Cents),
    };
}

void AssistantUsageMonthly::SetAlertSent(
    Transaction& transaction, int64_t monthDateUs, std::string_view tier,
    std::string_view alertColumn, int64_t amount) {
    const KeyValueTable row = GetMonth(transaction, monthDateUs, tier);
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantUsageMonthlyTable,
        DbSchema::kAssistantUsageMonthlyId, row.at(std::string(DbSchema::kAssistantUsageMonthlyId)),
        { { std::string(alertColumn), StringFromInt(amount) } });
}

}  // namespace TableHelpers
