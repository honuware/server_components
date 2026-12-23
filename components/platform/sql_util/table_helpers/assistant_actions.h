#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 2: the confirm cards shown, and what became of each
// (db_schema/assistant_tables.h).
class AssistantActions {
public:
    explicit AssistantActions(DatabaseHelper databaseHelper);
    AssistantActions(const AssistantActions&) = default;
    AssistantActions& operator=(const AssistantActions&) = default;
    ~AssistantActions() = default;

    // Adds a pending action. Returns its id. Throws when the conversation
    // already has one for that tool call.
    int64_t AddPendingAction(
        Transaction& transaction,
        int64_t conversationId,
        int64_t personId,
        std::string_view toolUseId,
        std::string_view toolName,
        std::string_view inputJson,
        std::string_view cardJson);

    KeyValueTable GetAction(Transaction& transaction, int64_t id) const;

    // The conversation's actions still waiting for an answer.
    KeyValueTableArray GetPendingActions(Transaction& transaction, int64_t conversationId) const;

    // Answers a pending action: confirmed, cancelled or expired, as of now. False,
    // changing nothing, when it is no longer pending, so of two answers at the
    // same moment only one counts.
    bool Decide(Transaction& transaction, int64_t id, std::string_view status);

    // What a confirmed action came to: done or failed. False, changing nothing,
    // when it isn't confirmed.
    bool SetResult(
        Transaction& transaction, int64_t id, std::string_view status, std::string_view resultJson);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
