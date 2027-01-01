#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// One message to store. The counts are the model call's that produced it, and
// stay 0 for a message nobody generated.
struct NewAssistantMessage {
    int64_t conversationId = 0;
    int position = 0;
    std::string role;         // a kAssistantMessagesRole* constant
    std::string contentJson;  // kept byte for byte
    std::string displayText;
    int64_t inputTokens = 0;
    int64_t outputTokens = 0;
    int64_t cacheReadTokens = 0;
    int64_t cacheWrite5mTokens = 0;
    int64_t cacheWrite1hTokens = 0;
    int64_t costMicros = 0;
    std::string stopReason;  // empty: stored as NULL
};

// Helpdesk Phase 2: a conversation's messages (db_schema/assistant_tables.h).
class AssistantMessages {
public:
    explicit AssistantMessages(DatabaseHelper databaseHelper);
    AssistantMessages(const AssistantMessages&) = default;
    AssistantMessages& operator=(const AssistantMessages&) = default;
    ~AssistantMessages() = default;

    // Returns its id. Throws when the conversation already has a message at
    // that position.
    int64_t AddMessage(Transaction& transaction, const NewAssistantMessage& message);

    KeyValueTable LookupMessage(Transaction& transaction, int64_t id) const;

    // In position order: the order they are sent back in.
    KeyValueTableArray GetMessages(Transaction& transaction, int64_t conversationId) const;

    // One of the kAssistantMessagesFeedback* constants. An empty feedback takes
    // the thumb back, and the note with it.
    void SetFeedback(
        Transaction& transaction, int64_t id, std::string_view feedback, std::string_view note);

    // For a message no request has sent yet: what Claude has read never changes.
    void ReplaceContent(Transaction& transaction, int64_t id, const std::string& contentJson);

    // Words the person won't be shown again, as others took their place. The model
    // still gets what it wrote.
    void HideWords(Transaction& transaction, int64_t id);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
