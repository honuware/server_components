#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/assistant/assistant_limits.h"
#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/engine/assistant_page_tools.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_tool.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/claude/claude_client.h"
#include "util/claude/claude_prices.h"

namespace Assistant {

// A turn's caps (2.6).
inline constexpr int kMostModelCalls = 8;
inline constexpr int kMostToolCalls = 12;
inline constexpr std::chrono::seconds kLongestTurn{25};
// A conversation whose prompt has passed this ends after the answer, which still
// has its tools: the person's next message starts a new one.
inline constexpr int64_t kLongestConversationTokens = 95'000;
// Claude Haiku 5.5 costs five times as much on a prompt over 100,000 tokens
// (Claude::kLongPromptTokens). A request that could reach this many goes without
// tools, so the answer comes now, and a result that would pass it isn't sent.
// What's left over is for the answer before it, up to kFewestReplyTokens, and the
// short notes that go with refused or unread results.
inline constexpr int64_t kPromptCeilingTokens = 96'000;
// How long one reply may be, the model's thinking and the call of a tool with many
// fields included. At 2,048 a whole class set up in one call was sometimes cut off
// before its card. Near the ceiling a reply gets less, so that with its prompt it
// stays under the price step.
inline constexpr int64_t kMostReplyTokens = 8'000;
inline constexpr int64_t kFewestReplyTokens = 2'048;
// What a reply to a prompt of this size may be.
constexpr int64_t ReplyTokensFor(int64_t promptTokens) {
    const int64_t left = kPromptCeilingTokens + kFewestReplyTokens - promptTokens;
    return left < kFewestReplyTokens ? kFewestReplyTokens
        : left > kMostReplyTokens ? kMostReplyTokens : left;
}
// What a message has to find free under the ceiling for what its tools return, or
// it starts a new conversation. The lookups of one answer have measured up to 4,800
// tokens, which MostTokens, counting 2 bytes a token and not 2.75, makes 6,600.
inline constexpr int64_t kLookupRoomTokens = 8'000;
// A second look (assistant_second_look.h) starts only with both of these left of
// the turn: the time it gets, and the time to write the answer again.
inline constexpr std::chrono::seconds kLongestSecondLook{6};
inline constexpr std::chrono::seconds kTimeToPutRight{5};
// What picking tools (assistant_tool_picker.h) gets, also with kTimeToPutRight left
// after it.
inline constexpr std::chrono::seconds kLongestPick{6};
inline constexpr int64_t kCardLifeUs = 10LL * 60 * 1'000'000;
// The same question within this long of the last time is asked again because the
// answer didn't do (kAssistantTroubleAskedAgain). Later, "What's on today?" is a
// new question.
inline constexpr int64_t kAskedAgainWithinUs = 60LL * 60 * 1'000'000;

// What the browser gets back.
struct TurnReply {
    enum class Outcome {
        Answered,
        Limited,         // `limit` says which one, and when it resets
        NotFound,        // no such conversation or card, or someone else's
        CardAnswered,    // the card was confirmed or cancelled already
        CardExpired,
    };
    struct Card {
        int64_t actionId = 0;
        Json::Value card;
        int64_t expiresUs = 0;
    };

    Outcome outcome = Outcome::Answered;
    TurnDecision limit;
    int64_t conversationId = 0;
    // The message went into a new conversation, not the one it was sent to.
    bool newConversation = false;
    int64_t messageId = 0;  // the reply's, for feedback
    std::string text;
    std::vector<std::string> steps;
    Json::JsonArray actions;  // for the browser, in order
    std::optional<Card> card;
    // What became of a card that was answered: done, failed or cancelled, and
    // what the site said when it failed.
    std::string cardStatus;
    std::string cardMessage;
    // The next message starts a new conversation.
    bool conversationOver = false;
    std::optional<int64_t> messagesLeft;
};

// A source without tool search, or that can't load tools during a chat for a studio
// that picks them, gets every tool loaded, and the log says so once for as long as
// the program runs. This lets it be said again, for a test.
void ForgetToolSearchWasMissing();

// Runs turns: the person's words or their answer to a card, the model's calls,
// the tools it asks for, and the reply. Every message is stored as it is sent
// and as it came back, so the next request begins with this one.
//
// It waits on the model, so it runs on an AssistantWorkerPool thread, and no
// database transaction is ever open while it waits or while a tool runs.
//
// Claude's searches for deferred tools come back inside its answer, done. They
// are stored and sent back with the rest of it and are otherwise nothing of
// ours: not run, not counted against a turn's tool calls, and no row in the
// tools' usage. A tool Claude found is looked up among the person's own like
// any other it asks for, so what they aren't allowed is refused the same.
class TurnRunner {
public:
    using SteadyTime = std::chrono::steady_clock::time_point;

    struct Parts {
        TransactionProviderPtr transactions;
        DatabaseHelper database;
        Secrets::SecretsHelperPtr secrets;
        Claude::ClaudeClientPtr claude;
        Claude::PriceTable prices;
        AssistantContextProviderPtr context;
        // Which studio this is, for the hash Claude knows the person by.
        std::string studioKey;
        // Every tool the site has for this person, page tools included, bound to
        // `page`. ToolSet then drops the ones their permissions don't allow.
        std::function<std::vector<AssistantTool>(
            Transaction&, const AssistantPerson&, std::shared_ptr<PageState> page)> makeTools;
        // Which of them Claude reads at once: the application's list and size.
        // As it is, nothing is deferred but a tool the site marked so.
        ToolLoading toolLoading;
        std::function<SteadyTime()> steadyNow = [] { return std::chrono::steady_clock::now(); };
    };

    // The tools `person` has, as their requests send them.
    static ToolSet MakeToolSet(const Parts& parts, Transaction& transaction, const AssistantPerson& person,
        std::shared_ptr<PageState> page, const AssistantSettings& settings);

    // Whether an open conversation, though under its limit, has no room left for these
    // words and for what the answer's lookups return, so they need a new one.
    static bool IsFull(const Parts& parts, Transaction& transaction, int64_t conversationId,
        const ToolSet& tools, const std::string& timeZone, const std::string& text, const PageContext& page);

    // `deadline`: when the browser's request has to be answered.
    TurnRunner(Parts parts, AssistantPerson person, SteadyTime deadline);

    // An empty conversation, with the tools and system text it keeps. In the
    // caller's transaction. Returns its id.
    int64_t StartConversation(Transaction& transaction);

    // `text` is what the person typed. A card still waiting is cancelled.
    TurnReply AnswerMessage(int64_t conversationId, const std::string& text, const PageContext& page);

    // Confirm runs the card's tool, once the person is found to still have it;
    // either way the model is told and says what comes next.
    TurnReply AnswerCard(int64_t actionId, bool confirm, const PageContext& page);

private:
    struct Turn {
        int64_t conversationId = 0;
        int64_t startedUs = 0;
        // The message as it was counted, to take back if the person gets nothing
        // for it. None for a card's answer, which isn't counted.
        std::optional<TurnDecision> unanswered;
        int nextPosition = 0;
        std::string toolsJson;
        std::vector<Claude::SystemBlock> system;
        std::vector<Claude::Message> messages;
        ToolSet tools;
        TurnReply reply;
        // The most tokens the next request's prompt could have (NextPromptTokens).
        int64_t promptTokens = 0;
        // For picking tools: who asks, when and where from.
        std::string whoAndWhere;
        // This turn's own system message, which can grow until a request has it.
        int64_t noticeId = 0;
        // A tool_addition is in the chat, or may come to be in it.
        bool toolChanges = false;
        bool pickedAgain = false;
        bool secondLooked = false;
        // The answer so far: words said beside calls that only acted for the
        // person, as opening a page does, or that tried to open one and were
        // refused. Words beside a lookup aren't the answer.
        std::string said;
        int64_t saidMessageId = 0;
        std::vector<int64_t> saidMessageIds;  // all of them; the one above is the last
        // A lookup, or anything else that isn't only acting, came after `said`, so
        // what it found hasn't been answered yet.
        bool lookedUpSince = false;
        // The answer a second look found fault with, or that said something can't be
        // done when there were more tools for it. The person gets it after all when
        // the turn can't finish another, and what went wrong with that one isn't
        // kept: `troublesBefore` is how many there were.
        std::optional<std::string> held;
        size_t troublesBefore = 0;
        // How the turn has gone wrong so far (kAssistantTrouble*), kept with the
        // conversation when it finishes.
        std::vector<std::string_view> troubles;
        std::string studioName;
        std::string timeZone;
        AssistantSettings settings;
    };
    struct ToolsRun {
        std::vector<ToolResultText> results;
        std::vector<std::pair<std::string, bool>> used;  // name, and whether refused; not the card's
        const Claude::ToolCall* cardCall = nullptr;
        Json::Value card;
        // Every call did something in the browser, or was for a page tool, which
        // may have been refused.
        bool onlyActed = false;
        bool pageRefused = false;  // one of the page tools' calls did nothing
    };

    AssistantContextProvider::Studio Studio(Transaction& transaction) const;
    // The same for the same person each time, and nobody else can tell whose it is.
    std::string UserId() const;
    AssistantLimits Limits(const Turn& turn) const;
    void LoadStudio(Transaction& transaction, Turn& turn) const;
    // Reads what the conversation has stored so far into the turn.
    void LoadConversation(Transaction& transaction, Turn& turn) const;
    std::vector<ToolResultText> SettleUnanswered(
        Transaction& transaction, int64_t conversationId, const KeyValueTableArray& rows) const;

    // Notes on the conversation whose answer didn't do that the person is asking
    // the same again. `rows`: what this turn's conversation has before `text`.
    void NoteAskedAgain(Transaction& transaction, const Turn& turn, const KeyValueTableArray& rows,
        const std::string& text) const;

    // Stores a message at the turn's next place, and adds it to the turn's own.
    int64_t Add(Transaction& transaction, Turn& turn, std::string_view role,
        const std::string& contentJson, const std::string& displayText,
        const Claude::Response* response = nullptr);

    // Runs `first` in a transaction, then the loop. Whatever goes wrong, the turn
    // is marked as over.
    TurnReply RunGuarded(Turn& turn, const std::function<void(Transaction&)>& first = {});
    void Loop(Turn& turn);
    // The tools to load for the person's message, by whole areas, in a picking call of
    // its own whose cost is recorded. Every tool there is when that call fails, runs
    // late or names none of them. Only what stays under the ceiling.
    // With `answer`, one that says something can't be done, and the `response` it came
    // in: only the areas of tools the call names that weren't loaded for it.
    std::vector<std::string> PickTools(
        Turn& turn, const std::string& answer = "", const Claude::Response* response = nullptr);
    // Of `areas` (all of them when it's empty), the tools that aren't in `loaded` and that
    // the chat has room for after the `used` tokens (0 when none are counted yet). An area
    // that doesn't fit is left out whole, and counted in `leftOut`.
    std::vector<std::string> ToolsThatFit(const Turn& turn, const std::set<std::string>& loaded,
        int64_t used, const std::set<std::string>& areas, size_t& leftOut) const;
    ToolsRun RunTools(Turn& turn, const Claude::Response& response, int& toolCalls);
    // Asks once more, without tools, a model that stopped without a word.
    void AskForWords(Turn& turn, const Claude::Response& response);
    // What in `answer` doesn't hold, asked of the model in a request of its own, its
    // cost recorded. Nothing when the setting is off, one was asked before in this
    // turn, there's no time left for it, or it failed: then the answer stands.
    // `unsent`: what the record has after the turn's own messages.
    std::vector<std::string> SecondLookFinds(Turn& turn, const std::string& answer,
        std::vector<Claude::Message> unsent = {}, const std::string& card = "");
    // Keeps the answer back and tells the model why, with `tools` loaded to do better.
    void PutRight(Turn& turn, const Claude::Response& response, const std::string& answer,
        const std::string& why, const std::vector<std::string>& tools = {});
    // What was said while acting isn't shown again, as the answer took its place.
    void TakeBackSaid(Transaction& transaction, Turn& turn);
    void RecordCall(Transaction& transaction, const Turn& turn, const Claude::Response& response,
        int64_t costMicros);
    // Ends the turn with words that aren't the model's, after any it said while
    // acting for the person. Without a `response` it failed: the message isn't
    // counted, whatever tools it ran, unless one gave the browser something to do.
    void EndWith(Turn& turn, const std::string& words, const Claude::Response* response = nullptr);
    // The turn is over: what went wrong in it is kept, and the next may start.
    void Finish(Transaction& transaction, Turn& turn);
    void TakeBackUnanswered(Transaction& transaction, const Turn& turn);

    Parts parts_;
    AssistantPerson person_;
    SteadyTime deadline_;
};

}  // namespace Assistant
