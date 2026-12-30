#include "assistant_conversation_troubles.h"

#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAddTrouble =
    "INSERT INTO assistant_conversation_troubles (conversation_id, trouble) VALUES ($1, $2) "
    "ON CONFLICT (conversation_id, trouble) DO NOTHING";

constexpr std::string_view kSqlGetTroubles =
    "SELECT trouble FROM assistant_conversation_troubles WHERE conversation_id = $1 ORDER BY id";

}  // namespace

void AssistantConversationTroubles::AddTrouble(
    Transaction& transaction, int64_t conversationId, std::string_view trouble) {
    transaction.RunSqlStatement(kSqlAddTrouble, StringFromInt(conversationId), trouble);
}

std::vector<std::string> AssistantConversationTroubles::GetTroubles(
    Transaction& transaction, int64_t conversationId) const {
    std::vector<std::string> troubles;
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlGetTroubles, StringFromInt(conversationId));
    for (const KeyValueTable& row : rows) troubles.push_back(row.at("trouble"));
    return troubles;
}

}  // namespace TableHelpers
