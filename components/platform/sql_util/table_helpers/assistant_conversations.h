#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 2: one conversation with the assistant per row
// (db_schema/assistant_tables.h). Deleting one deletes its messages and actions.
class AssistantConversations {
public:
    explicit AssistantConversations(DatabaseHelper databaseHelper);
    AssistantConversations(const AssistantConversations&) = default;
    AssistantConversations& operator=(const AssistantConversations&) = default;
    ~AssistantConversations() = default;

    // Adds an open conversation, its last message now. Returns its id.
    int64_t AddConversation(
        Transaction& transaction,
        int64_t personId,
        std::string_view tier,
        std::string_view toolsHash,
        std::string_view systemHash);

    KeyValueTable GetConversation(Transaction& transaction, int64_t id) const;

    // One of the kAssistantConversationsStatus* constants.
    void SetStatus(Transaction& transaction, int64_t id, std::string_view status);

    // Marks a turn as being answered since startedUs, and that as the time of
    // the last message.
    void StartTurn(Transaction& transaction, int64_t id, int64_t startedUs);

    // Marks no turn as being answered, but only while the one that started at
    // startedUs still is: a turn that took so long another was let in must not
    // clear the newer one's mark. True when it did.
    bool FinishTurn(Transaction& transaction, int64_t id, int64_t startedUs);

    // Whether any of the person's conversations has a turn that started after
    // sinceUs and hasn't finished.
    bool HasTurnStartedSince(Transaction& transaction, int64_t personId, int64_t sinceUs) const;

    // Adds one model call: its cost, and its prompt if it's the largest so far.
    void AddModelCall(
        Transaction& transaction, int64_t id, int64_t promptTokens, int64_t costMicros);

    // Deletes every conversation whose last message is before beforeUs. Returns
    // how many.
    int64_t DeleteLastMessagedBefore(Transaction& transaction, int64_t beforeUs);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
