#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/engine/assistant_turn_runner.h"

namespace Assistant {

// Helpdesk Phase 12: a signed-out visitor's turns, run by the same TurnRunner as
// everybody's. The runner writes the rules and the first message for someone
// signed in, so a visitor's conversation is started here instead, with their
// own; from then on the runner sends what the conversation was started with.

// The visitor as the runner takes who is asking: no name, no permissions, and an
// id that is nobody's (TableHelpers::AskerIdOfVisitor).
AssistantPerson VisitorAsPerson(int64_t visitorAskerId);

// `inner`, for a visitor's turns: it is asked for the studio's name and time
// zone, and never about the person. Its KnowledgeText throws, which stops the
// runner from starting a conversation with a signed-in person's rules.
AssistantContextProviderPtr MakeVisitorContext(AssistantContextProviderPtr inner);

// Runs one message. `parts` is the runner's, with MakeVisitorTools' tools and
// MakeVisitorContext's context. A conversation that has ended or is full, or whose tools have
// changed, is followed by a new one, as the runner does for others.
class VisitorTurns {
public:
    // The two system blocks: VisitorRulesText, and what the site publishes.
    struct Prompt {
        std::string rules;
        std::string knowledge;
        // AssistantContextProvider::SharedText, for visitors.
        std::string shared;
    };
    using MakePrompt = std::function<Prompt(const AssistantContextProvider::Studio&)>;

    VisitorTurns(TurnRunner::Parts parts, MakePrompt makePrompt, int64_t visitorAskerId);

    // In the caller's transaction. Returns its id.
    int64_t StartConversation(Transaction& transaction);

    TurnReply AnswerMessage(int64_t conversationId, const std::string& text,
        const PageContext& page, TurnRunner::SteadyTime deadline);

private:
    ToolSet Tools(Transaction& transaction) const;

    TurnRunner::Parts parts_;
    MakePrompt makePrompt_;
    AssistantPerson visitor_;
};

}  // namespace Assistant
