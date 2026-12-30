#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"

namespace TableHelpers {

// Helpdesk useful 3a: the ways a conversation went wrong
// (db_schema/assistant_tables.h). They go when the conversation does.
class AssistantConversationTroubles {
public:
    AssistantConversationTroubles() = default;
    AssistantConversationTroubles(const AssistantConversationTroubles&) = default;
    AssistantConversationTroubles& operator=(const AssistantConversationTroubles&) = default;
    ~AssistantConversationTroubles() = default;

    // One of the kAssistantTrouble* constants. Adding one it has already changes
    // nothing.
    void AddTrouble(Transaction& transaction, int64_t conversationId, std::string_view trouble);

    // In the order they first happened.
    std::vector<std::string> GetTroubles(Transaction& transaction, int64_t conversationId) const;
};

}  // namespace TableHelpers
