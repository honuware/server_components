#include "assistant_reads.h"

#include <string>

#include "db_schema/assistant_tables.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlGetUsageSince =
    "SELECT * FROM assistant_usage_monthly WHERE month_date_us >= $1 ORDER BY month_date_us, id";

constexpr std::string_view kSqlCountPeopleAtLimit =
    "SELECT COUNT(*) FROM ("
    "SELECT SUM(messages) AS messages, "
    "(ARRAY_AGG(tier ORDER BY day_date_us DESC, id DESC))[1] AS tier "
    "FROM assistant_person_usage_daily WHERE day_date_us >= $1 GROUP BY person_id) AS sent "
    "WHERE tier = $2 AND messages >= $3::bigint";

constexpr std::string_view kSqlCountVisitorsAtLimit =
    "SELECT COUNT(*) FROM ("
    "SELECT 1 FROM assistant_visitor_usage_daily WHERE counted_by = $1 AND day_date_us >= $2 "
    "GROUP BY counted_key HAVING SUM(messages) >= $3::bigint) AS sent";

constexpr std::string_view kSqlFlagged =
    "SELECT c.id, c.tier, c.created_us, c.last_message_us, COUNT(*) AS flags "
    "FROM assistant_conversations c JOIN assistant_messages m ON m.conversation_id = c.id "
    "WHERE m.feedback = 'down' AND ";

constexpr std::string_view kSqlGetAnsweringConversation =
    "SELECT COALESCE((SELECT id FROM assistant_conversations "
    "WHERE person_id = $1 AND turn_started_us IS NOT NULL "
    "ORDER BY turn_started_us DESC, id DESC LIMIT 1), 0)";

// By the name's text, which can also match a reply that only mentions it: the
// caller reads the blocks.
constexpr std::string_view kSqlGetEarlierRepliesCalling =
    "SELECT m.* FROM assistant_conversations this "
    "JOIN assistant_conversations c ON c.person_id = this.person_id AND c.id < this.id "
    "JOIN assistant_messages m ON m.conversation_id = c.id "
    "WHERE this.id = $1 AND m.role = 'assistant' AND STRPOS(m.content_json, $2) > 0 "
    "ORDER BY m.id";

constexpr std::string_view kSqlGetConfirmedAction =
    "SELECT * FROM assistant_actions "
    "WHERE conversation_id = $1 AND tool_name = $2 AND status = 'confirmed' "
    "ORDER BY id DESC LIMIT 1";

KeyValueTable FirstOrNone(const KeyValueTableArray& rows) {
    return rows.empty() ? KeyValueTable{} : rows.front();
}

}  // namespace

KeyValueTableArray AssistantReads::GetUsageSince(
    Transaction& transaction, int64_t monthDateUs) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlGetUsageSince, StringFromInt(monthDateUs));
}

int64_t AssistantReads::CountPeopleAtLimit(
    Transaction& transaction, int64_t monthDateUs, std::string_view tier, int64_t limit) const {
    if (tier == DbSchema::kAssistantTierVisitor) {
        return std::stoll(transaction.RunSqlStatementReturningOneValue(
            kSqlCountVisitorsAtLimit, DbSchema::kAssistantVisitorUsageDailyByBrowser,
            StringFromInt(monthDateUs), StringFromInt(limit)));
    }
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlCountPeopleAtLimit, StringFromInt(monthDateUs), tier, StringFromInt(limit)));
}

KeyValueTableArray AssistantReads::GetFlagged(
    Transaction& transaction, int64_t beforeId, int64_t limit) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSqlFlagged)
            + "($1::bigint = 0 OR c.id < $1::bigint) GROUP BY c.id ORDER BY c.id DESC LIMIT $2::bigint",
        StringFromInt(beforeId), StringFromInt(limit));
}

KeyValueTable AssistantReads::GetFlaggedConversation(
    Transaction& transaction, int64_t conversationId) const {
    return FirstOrNone(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSqlFlagged) + "c.id = $1 GROUP BY c.id", StringFromInt(conversationId)));
}

int64_t AssistantReads::GetAnsweringConversation(Transaction& transaction, int64_t personId) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        kSqlGetAnsweringConversation, StringFromInt(personId)));
}

KeyValueTableArray AssistantReads::GetEarlierRepliesCalling(
    Transaction& transaction, int64_t conversationId, std::string_view toolName) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlGetEarlierRepliesCalling, StringFromInt(conversationId), toolName);
}

KeyValueTable AssistantReads::GetConfirmedAction(
    Transaction& transaction, int64_t conversationId, std::string_view toolName) const {
    return FirstOrNone(transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlGetConfirmedAction, StringFromInt(conversationId), toolName));
}

}  // namespace TableHelpers
