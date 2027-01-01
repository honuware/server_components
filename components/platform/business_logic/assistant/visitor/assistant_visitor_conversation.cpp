#include "business_logic/assistant/visitor/assistant_visitor_conversation.h"

#include <stdexcept>
#include <utility>

#include "business_logic/assistant/assistant_limits.h"
#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/visitor/assistant_visitor_prompt.h"
#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_prompt_snapshots.h"
#include "util/aws/aws_signature.h"

namespace Assistant {

namespace {

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

class VisitorContext : public AssistantContextProvider {
public:
    explicit VisitorContext(AssistantContextProviderPtr inner) : inner_(std::move(inner)) {}

    std::vector<std::string> StaffPermissions() const override { return {}; }
    std::string StudioName(const Studio& studio) override { return inner_->StudioName(studio); }
    std::string StudioTimeZone(const Studio& studio) override { return inner_->StudioTimeZone(studio); }
    std::string KnowledgeText(const Studio&, const AssistantPerson&) override {
        throw std::logic_error("a visitor's conversation is started by VisitorTurns");
    }
    std::string PersonFacts(const Studio&, const AssistantPerson&) override { return ""; }

private:
    AssistantContextProviderPtr inner_;
};

}  // namespace

AssistantPerson VisitorAsPerson(int64_t visitorAskerId) {
    AssistantPerson visitor;
    visitor.id = visitorAskerId;
    visitor.tier = Tier::Visitor;
    return visitor;
}

AssistantContextProviderPtr MakeVisitorContext(AssistantContextProviderPtr inner) {
    return std::make_shared<VisitorContext>(std::move(inner));
}

VisitorTurns::VisitorTurns(TurnRunner::Parts parts, MakePrompt makePrompt, int64_t visitorAskerId)
    : parts_(std::move(parts)), makePrompt_(std::move(makePrompt)), visitor_(VisitorAsPerson(visitorAskerId)) {
}

// Sent as the runner sends them: it compares its own hash with the one saved here,
// and takes a difference for changed tools.
ToolSet VisitorTurns::Tools(Transaction& transaction) const {
    return TurnRunner::MakeToolSet(parts_, transaction, visitor_, std::make_shared<PageState>(),
        LoadAssistantSettings(transaction, *parts_.secrets));
}

int64_t VisitorTurns::StartConversation(Transaction& transaction) {
    const AssistantContextProvider::Studio studio{transaction, parts_.database, *parts_.secrets};
    const ToolSet tools = Tools(transaction);
    const Prompt prompt = makePrompt_(studio);
    const std::string systemJson = SystemJson({prompt.rules, prompt.knowledge}, prompt.shared);
    const std::string systemHash = Aws::Sha256Hex(systemJson);
    TableHelpers::AssistantPromptSnapshots(parts_.database)
        .SaveSnapshot(transaction, tools.Hash(), systemHash, tools.ToolsJson(), systemJson);
    const int64_t id = TableHelpers::AssistantConversations(parts_.database).AddConversation(
        transaction, visitor_.id, TierName(Tier::Visitor), tools.Hash(), systemHash);
    // A conversation that already has a message isn't given the runner's first
    // system message, which says that the person has an account. The visitor's
    // first words join this one.
    TableHelpers::AssistantMessages(parts_.database).AddMessage(transaction, {
        .conversationId = id,
        .position = 0,
        .role = std::string(DbSchema::kAssistantMessagesRoleUser),
        .contentJson = TextContent({VisitorOpeningText()}),
    });
    AssistantLimits(parts_.database, LoadAssistantSettings(transaction, *parts_.secrets),
        parts_.context->StudioTimeZone(studio), parts_.secrets).RecordConversation(transaction, Tier::Visitor);
    return id;
}

TurnReply VisitorTurns::AnswerMessage(int64_t conversationId, const std::string& text,
    const PageContext& page, TurnRunner::SteadyTime deadline) {
    int64_t current = conversationId;
    parts_.transactions->RunInTransaction([&](Transaction& transaction) {
        TableHelpers::AssistantConversations conversations(parts_.database);
        const KeyValueTable conversation = conversations.GetConversation(transaction, conversationId);
        // The runner says so when it isn't theirs.
        if (conversation.empty()
            || Column(conversation, DbSchema::kAssistantConversationsPersonId)
                != StringFromInt(visitor_.id)) {
            return;
        }
        const bool open = Column(conversation, DbSchema::kAssistantConversationsStatus)
            == DbSchema::kAssistantConversationsStatusOpen;
        const AssistantContextProvider::Studio studio{transaction, parts_.database, *parts_.secrets};
        const ToolSet tools = Tools(transaction);
        const bool full = open
            && TurnRunner::IsFull(parts_, transaction, conversationId, tools,
                parts_.context->StudioTimeZone(studio), text, page);
        if (open && !full
            && Column(conversation, DbSchema::kAssistantConversationsToolsHash) == tools.Hash()) {
            return;
        }
        // Not for a message that can't be sent: the runner turns it away.
        const AssistantLimits limits(parts_.database,
            LoadAssistantSettings(transaction, *parts_.secrets),
            parts_.context->StudioTimeZone(studio), parts_.secrets);
        if (!limits.Check(transaction, Tier::Visitor, visitor_.id).Allowed()) return;
        if (open) {
            conversations.SetStatus(transaction, conversationId,
                full ? DbSchema::kAssistantConversationsStatusCapped
                     : DbSchema::kAssistantConversationsStatusEnded);
        }
        current = StartConversation(transaction);
    });
    TurnReply reply = TurnRunner(parts_, visitor_, deadline).AnswerMessage(current, text, page);
    reply.newConversation = reply.newConversation || current != conversationId;
    return reply;
}

}  // namespace Assistant
