#include "business_logic/assistant/assistant_retention.h"

#include <algorithm>
#include <string>

#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_person_usage_daily.h"
#include "sql_util/table_helpers/assistant_prompt_snapshots.h"
#include "sql_util/table_helpers/assistant_visitor_usage_daily.h"
#include "sql_util/table_helpers/assistant_visitors.h"

namespace Assistant {

namespace {

constexpr int64_t kDayUs = 24LL * 3'600LL * 1'000'000LL;

}  // namespace

int64_t VisitorRetentionDays(const AssistantSettings& settings) {
    return std::min(settings.retentionDays, kVisitorRetentionDays);
}

RetentionResult RunAssistantRetention(
    Transaction& transaction, DatabaseHelper databaseHelper, const Secrets::SecretsHelper& secrets) {
    const AssistantSettings settings = LoadAssistantSettings(transaction, secrets);
    const int64_t nowUs =
        std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));

    RetentionResult result;
    TableHelpers::AssistantConversations conversations(databaseHelper);
    result.visitorConversationsDeleted = conversations.DeleteVisitorsLastMessagedBefore(
        transaction, nowUs - VisitorRetentionDays(settings) * kDayUs);
    result.conversationsDeleted = result.visitorConversationsDeleted
        + conversations.DeleteLastMessagedBefore(
            transaction, nowUs - settings.retentionDays * kDayUs);
    result.visitorsDeleted = TableHelpers::AssistantVisitors(databaseHelper)
        .DeleteAcknowledgedBefore(transaction, nowUs - kVisitorKeptDays * kDayUs);
    // After the conversations, so theirs go in the same run. A snapshot used in
    // the last day stays: a conversation starting with it right now isn't
    // visible here yet.
    result.snapshotsDeleted = TableHelpers::AssistantPromptSnapshots(databaseHelper)
        .DeleteUnused(transaction, nowUs - kDayUs);
    result.personUsageDeleted = TableHelpers::AssistantPersonUsageDaily(databaseHelper)
        .DeleteBefore(transaction, nowUs - kPersonUsageKeptDays * kDayUs);
    result.visitorUsageDeleted = TableHelpers::AssistantVisitorUsageDaily(databaseHelper)
        .DeleteBefore(transaction, nowUs - kPersonUsageKeptDays * kDayUs);
    return result;
}

}  // namespace Assistant
