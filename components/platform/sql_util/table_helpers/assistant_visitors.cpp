#include "assistant_visitors.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAcknowledge =
    "INSERT INTO assistant_visitors (visitor_key, address_key, notice_version) VALUES ($1, $2, $3) "
    "ON CONFLICT (visitor_key) DO UPDATE SET address_key = EXCLUDED.address_key, "
    "notice_version = EXCLUDED.notice_version, acknowledged_us = now_us() RETURNING id";

constexpr std::string_view kSqlCountNewSince =
    "SELECT count(*) FROM assistant_visitors WHERE address_key = $1 AND created_us > $2";

constexpr std::string_view kSqlDeleteAcknowledgedBefore =
    "WITH gone AS (DELETE FROM assistant_visitors "
    "WHERE acknowledged_us < $1 RETURNING 1) SELECT count(*) FROM gone";

}  // namespace

AssistantVisitors::AssistantVisitors(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

int64_t AssistantVisitors::Acknowledge(
    Transaction& transaction, std::string_view visitorKey, std::string_view addressKey,
    int noticeVersion) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlAcknowledge, visitorKey, addressKey, StringFromInt(noticeVersion)));
}

KeyValueTable AssistantVisitors::GetVisitor(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kAssistantVisitorsTable,
        DbSchema::kAssistantVisitorsId, StringFromInt(id));
}

KeyValueTable AssistantVisitors::GetVisitorByKey(
    Transaction& transaction, std::string_view visitorKey) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kAssistantVisitorsTable,
        DbSchema::kAssistantVisitorsVisitorKey, visitorKey);
}

void AssistantVisitors::SetAddress(
    Transaction& transaction, int64_t id, std::string_view addressKey) {
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kAssistantVisitorsTable,
        DbSchema::kAssistantVisitorsId, StringFromInt(id),
        { { std::string(DbSchema::kAssistantVisitorsAddressKey), std::string(addressKey) } });
}

int64_t AssistantVisitors::CountNewSince(
    Transaction& transaction, std::string_view addressKey, int64_t sinceUs) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlCountNewSince, addressKey, StringFromInt(sinceUs)));
}

int64_t AssistantVisitors::DeleteAcknowledgedBefore(Transaction& transaction, int64_t beforeUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlDeleteAcknowledgedBefore, StringFromInt(beforeUs)));
}

}  // namespace TableHelpers
