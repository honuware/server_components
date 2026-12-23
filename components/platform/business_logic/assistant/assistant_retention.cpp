#include "business_logic/assistant/assistant_retention.h"

#include <string>

#include "business_logic/assistant/assistant_settings.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_person_usage_daily.h"
#include "sql_util/table_helpers/assistant_prompt_snapshots.h"

namespace Assistant {

namespace {

constexpr int64_t kDayUs = 24LL * 3'600LL * 1'000'000LL;

}  // namespace

RetentionResult RunAssistantRetention(
    Transaction& transaction, DatabaseHelper databaseHelper, const Secrets::SecretsHelper& secrets) {
    const AssistantSettings settings = LoadAssistantSettings(transaction, secrets);
    const int64_t nowUs =
        std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));

    RetentionResult result;
    result.conversationsDeleted = TableHelpers::AssistantConversations(databaseHelper)
        .DeleteLastMessagedBefore(transaction, nowUs - settings.retentionDays * kDayUs);
    // After the conversations, so theirs go in the same run. A snapshot used in
    // the last day stays: a conversation starting with it right now isn't
    // visible here yet.
    result.snapshotsDeleted = TableHelpers::AssistantPromptSnapshots(databaseHelper)
        .DeleteUnused(transaction, nowUs - kDayUs);
    result.personUsageDeleted = TableHelpers::AssistantPersonUsageDaily(databaseHelper)
        .DeleteBefore(transaction, nowUs - kPersonUsageKeptDays * kDayUs);
    return result;
}

}  // namespace Assistant
