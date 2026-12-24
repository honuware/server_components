#include "assistant_visitor_usage_daily.h"

#include <string>

#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAddMessage =
    "INSERT INTO assistant_visitor_usage_daily AS u (counted_by, counted_key, day_date_us, messages) "
    "VALUES ($1, $2, $3, 1) "
    "ON CONFLICT (counted_by, counted_key, day_date_us) DO UPDATE SET messages = u.messages + 1";

constexpr std::string_view kSqlRemoveMessage =
    "UPDATE assistant_visitor_usage_daily SET messages = messages - 1 "
    "WHERE counted_by = $1 AND counted_key = $2 AND day_date_us = $3 AND messages > 0";

constexpr std::string_view kSqlGetCounts =
    "SELECT COALESCE(SUM(messages) FILTER (WHERE day_date_us = $3), 0)::bigint AS day, "
    "COALESCE(SUM(messages), 0)::bigint AS month FROM assistant_visitor_usage_daily "
    "WHERE counted_by = $1 AND counted_key = $2 AND day_date_us >= $4 AND day_date_us <= $3";

constexpr std::string_view kSqlDeleteBefore =
    "WITH gone AS (DELETE FROM assistant_visitor_usage_daily "
    "WHERE day_date_us < $1 RETURNING 1) SELECT count(*) FROM gone";

}  // namespace

AssistantVisitorUsageDaily::AssistantVisitorUsageDaily(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

void AssistantVisitorUsageDaily::AddMessage(
    Transaction& transaction, std::string_view countedBy, std::string_view key,
    int64_t dayDateUs) {
    transaction.RunSqlStatement(kSqlAddMessage, countedBy, key, StringFromInt(dayDateUs));
}

void AssistantVisitorUsageDaily::RemoveMessage(
    Transaction& transaction, std::string_view countedBy, std::string_view key,
    int64_t dayDateUs) {
    transaction.RunSqlStatement(kSqlRemoveMessage, countedBy, key, StringFromInt(dayDateUs));
}

AssistantVisitorUsageDaily::Counts AssistantVisitorUsageDaily::GetCounts(
    Transaction& transaction, std::string_view countedBy, std::string_view key,
    int64_t dayDateUs, int64_t monthDateUs) const {
    const KeyValueTable row = transaction.RunSqlStatementReturningOneRow(
        kSqlGetCounts, countedBy, key, StringFromInt(dayDateUs), StringFromInt(monthDateUs));
    return Counts{ std::stoll(row.at("day")), std::stoll(row.at("month")) };
}

int64_t AssistantVisitorUsageDaily::DeleteBefore(Transaction& transaction, int64_t beforeDateUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlDeleteBefore, StringFromInt(beforeDateUs)));
}

}  // namespace TableHelpers
