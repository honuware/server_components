#include "assistant_person_usage_daily.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAddMessage =
    "INSERT INTO assistant_person_usage_daily AS u (person_id, day_date_us, tier, messages) "
    "VALUES ($1, $2, $3, 1) "
    "ON CONFLICT (person_id, day_date_us, tier) DO UPDATE SET messages = u.messages + 1";

constexpr std::string_view kSqlRemoveMessage =
    "UPDATE assistant_person_usage_daily SET messages = messages - 1 "
    "WHERE person_id = $1 AND day_date_us = $2 AND tier = $3 AND messages > 0";

constexpr std::string_view kSqlGetCounts =
    "SELECT COALESCE(SUM(messages) FILTER (WHERE day_date_us = $2), 0)::bigint AS day, "
    "COALESCE(SUM(messages), 0)::bigint AS month "
    "FROM assistant_person_usage_daily "
    "WHERE person_id = $1 AND day_date_us >= $3 AND day_date_us <= $2";

constexpr std::string_view kSqlDeleteBefore =
    "WITH gone AS (DELETE FROM assistant_person_usage_daily "
    "WHERE day_date_us < $1 RETURNING 1) SELECT count(*) FROM gone";

}  // namespace

AssistantPersonUsageDaily::AssistantPersonUsageDaily(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

void AssistantPersonUsageDaily::AddMessage(
    Transaction& transaction, int64_t personId, int64_t dayDateUs, std::string_view tier) {
    transaction.RunSqlStatement(
        kSqlAddMessage, StringFromInt(personId), StringFromInt(dayDateUs), tier);
}

void AssistantPersonUsageDaily::RemoveMessage(
    Transaction& transaction, int64_t personId, int64_t dayDateUs, std::string_view tier) {
    transaction.RunSqlStatement(
        kSqlRemoveMessage, StringFromInt(personId), StringFromInt(dayDateUs), tier);
}

AssistantPersonUsageDaily::Counts AssistantPersonUsageDaily::GetCounts(
    Transaction& transaction, int64_t personId, int64_t dayDateUs, int64_t monthDateUs) const {
    const KeyValueTable row = transaction.RunSqlStatementReturningOneRow(
        kSqlGetCounts, StringFromInt(personId), StringFromInt(dayDateUs), StringFromInt(monthDateUs));
    return Counts{ std::stoll(row.at("day")), std::stoll(row.at("month")) };
}

int64_t AssistantPersonUsageDaily::DeleteBefore(Transaction& transaction, int64_t beforeDateUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlDeleteBefore, StringFromInt(beforeDateUs)));
}

}  // namespace TableHelpers
