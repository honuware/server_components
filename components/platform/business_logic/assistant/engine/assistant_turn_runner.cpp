#include "business_logic/assistant/engine/assistant_turn_runner.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <stdexcept>
#include <utility>

#include "business_logic/assistant/engine/assistant_same_question.h"
#include "business_logic/assistant/engine/assistant_second_look.h"
#include "business_logic/assistant/engine/assistant_text.h"
#include "business_logic/assistant/engine/assistant_tool_picker.h"
#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "sql_util/table_helpers/assistant_actions.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_prompt_snapshots.h"
#include "sql_util/table_helpers/assistant_reads.h"
#include "util/aws/aws_signature.h"
#include "util/claude/raw_json.h"
#include "util/logging.h"

namespace Assistant {

namespace {

// Too little time for the model to say anything.
constexpr std::chrono::seconds kShortestCall{1};

constexpr const char* kNoTime =
    "That took too long, so I stopped. Try asking for a smaller part of it.";
constexpr const char* kNoRoom = "I ran out of room, ask me again more narrowly.";
constexpr const char* kTooManySteps =
    "That took more steps than I can do at once. Try asking for a smaller part of it.";
constexpr const char* kUnavailable = "I can't answer right now. Try again in a moment.";
constexpr const char* kNeverFinished = "I didn't get to finish that answer.";
// The fixed lines for a model asked twice that wrote nothing either time. The
// first is for a turn that did nothing for the person, the second for one that
// did, which asking again for the same might do twice.
constexpr const char* kNoWords =
    "Something went wrong while I was writing my answer, and it came out empty. Ask me again and I'll "
    "have another try.";
constexpr const char* kDidButNoWords =
    "That worked, but something went wrong while I was writing my answer. If you still need one, ask me "
    "and I'll have another try.";
constexpr const char* kDone = "Done.";
// For a model that looked things up or acted, then stopped without a word.
constexpr const char* kSayIt =
    "The person has read nothing from you yet. Answer their message now, in words, from what the tools told you.";
// The same for one that wrote beside a page, then looked something up.
constexpr const char* kSayTheRest =
    "The person has read only what you wrote before your last tool calls. Answer their message now, in "
    "words, from what the tools told you since.";
// Between the site's own message and a note asking for words: the API takes one
// system message in a place, and no user message straight after it.
constexpr const char* kWroteNothing = "(No answer was written.)";
constexpr const char* kFromTheWebsite = "(A note from the website, not from the person.) ";
// For a model that wrote beside calls that only acted, which often writes it all
// again. It goes in a user message, so it says whose words it is.
constexpr const char* kAlreadySaid =
    "(A note from the website, not from the person.) What you wrote beside these calls is already "
    "part of your reply, and the person will read it. Now add only what is new, such as an answer "
    "you haven't given yet. If there is nothing new, write nothing.";
constexpr const char* kOneDidNothing =
    " One of these calls did nothing, so if what you wrote says it did, put that right.";
// In place of a result that would take the next request past the ceiling.
constexpr const char* kTooLongToRead =
    "This ran, but its result is too long to read in what's left of this chat. Don't run it again as it "
    "is: ask for less, or answer with what you have.";

// Leaves a transaction, undoing it, with an answer for the person.
struct Stop {
    TurnReply reply;
};

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

int64_t NowUs(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
}

TurnReply Only(TurnReply::Outcome outcome) {
    TurnReply reply;
    reply.outcome = outcome;
    return reply;
}

TurnReply Limited(TurnDecision decision) {
    TurnReply reply = Only(TurnReply::Outcome::Limited);
    reply.limit = std::move(decision);
    return reply;
}

TurnReply StillAnswering() {
    TurnDecision decision;
    decision.limit = Limit::StillAnswering;
    decision.message = "Still answering your last message.";
    return Limited(std::move(decision));
}

std::string NotRun(std::string_view why) {
    return Json::Value(Json::JsonObject{{"not_run", Json::Value(why)}}).ToString();
}

ToolOutcome NoSuchTool() {
    return ToolOutcome::Refused(
        "not_allowed", "The person can't do that any more, or never could.");
}

// Calls one of a tool's functions. What it throws is for the log: it may quote
// the database.
ToolOutcome Call(const AssistantTool& tool, const AssistantTool::Function& function,
    const std::string& inputJson) {
    try {
        if (!Claude::IsJson(inputJson)) return ToolOutcome::Refused("bad_input", "The input isn't JSON.");
        const Json::Value input = Json::Value::FromText(inputJson);
        const std::string problem = SchemaProblem(tool.schema, input);
        if (!problem.empty()) return ToolOutcome::Refused("bad_input", problem);
        return function(input);
    } catch (const std::exception& e) {
        LogError() << "[assistant] event=tool_failed tool=" << tool.name << " error=\"" << e.what()
                   << "\"\n";
    } catch (...) {
        LogError() << "[assistant] event=tool_failed tool=" << tool.name << "\n";
    }
    return ToolOutcome::Refused("failed", "Something went wrong on the website. Nothing more is known.");
}

// Whether `last` is what was just said. Some models write it all again, whatever
// they're told.
bool SaidAlready(const std::string& before, const std::string& last) {
    return !IsBlank(last) && (before == last || before.ends_with("\n\n" + last));
}

// What the person reads: what was said while acting for them, then the last words.
std::string Joined(const std::string& before, const std::string& last) {
    if (IsBlank(last) || SaidAlready(before, last)) return before;
    return before.empty() ? last : before + "\n\n" + last;
}

std::atomic<bool> toolSearchMissingSaid{false};

template <typename Names>
std::string WithCommas(const Names& names) {
    std::string joined;
    for (const std::string& name : names) joined += (joined.empty() ? "" : ",") + name;
    return joined;
}

// What loading one of `tools` adds to the prompt.
std::function<int64_t(const std::string&)> ToolTokens(const ToolSet& tools) {
    return [&tools](const std::string& name) { return LikelyTokens(tools.DefinitionBytes(name)); };
}

ToolResultText ResultFor(const std::string& toolUseId, const ToolOutcome& outcome) {
    return {toolUseId, outcome.content.ToString(), outcome.kind == ToolOutcome::Kind::Refused};
}

// `result` as it can be sent with `room` tokens left before the ceiling, which it
// then takes from. A refusal is short, and says what the model has to know.
ToolResultText ThatFits(ToolResultText result, int64_t& room) {
    const auto tokens = [](const std::string& text) { return MostTokens(Claude::JsonString(text)); };
    const std::string tooLong =
        Json::Value(Json::JsonObject{{"not_shown", Json::Value(kTooLongToRead)}}).ToString();
    if (!result.isError && tokens(result.text) > std::max(room, tokens(tooLong))) result.text = tooLong;
    room -= tokens(result.text);
    return result;
}

}  // namespace

void ForgetToolSearchWasMissing() {
    toolSearchMissingSaid = false;
}

TurnRunner::TurnRunner(Parts parts, AssistantPerson person, SteadyTime deadline)
    : parts_(std::move(parts)), person_(std::move(person)), deadline_(deadline) {
}

AssistantContextProvider::Studio TurnRunner::Studio(Transaction& transaction) const {
    return {transaction, parts_.database, *parts_.secrets};
}

std::string TurnRunner::UserId() const {
    return Aws::Sha256Hex("assistant-user:" + parts_.studioKey + ":" + StringFromInt(person_.id));
}

AssistantLimits TurnRunner::Limits(const Turn& turn) const {
    return AssistantLimits(parts_.database, turn.settings, turn.timeZone, parts_.secrets);
}

ToolSet TurnRunner::MakeToolSet(const Parts& parts, Transaction& transaction, const AssistantPerson& person,
    std::shared_ptr<PageState> page, const AssistantSettings& settings) {
    const bool offered = parts.claude->OffersToolSearch()
        && (!settings.pickTools || parts.claude->OffersToolChanges());
    ToolSet tools(parts.makeTools(transaction, person, std::move(page)), person.permissions,
        parts.toolLoading, offered, settings.pickTools);
    if (tools.LoadedForLackOfSearch() && !toolSearchMissingSaid.exchange(true)) {
        LogWarning() << "[assistant] event="
                     << (settings.pickTools ? "pick_tools_unavailable" : "tool_search_unavailable")
                     << " tools=" << tools.Tools().size() << " note=\"this source "
                     << (settings.pickTools ? "can't load tools during a chat" : "has no tool search")
                     << ", so every tool is sent loaded\"\n";
    }
    return tools;
}

bool TurnRunner::IsFull(const Parts& parts, Transaction& transaction, int64_t conversationId,
    const ToolSet& tools, const std::string& timeZone, const std::string& text, const PageContext& page) {
    return NextPromptTokens(TableHelpers::AssistantMessages(parts.database)
               .GetMessages(transaction, conversationId), ToolTokens(tools))
        + MostTokens(UserContent({}, text))
        + MostTokens(TextContent({TurnNoticeText(NowUs(transaction), timeZone, page, 0)}))
        + kLookupRoomTokens
        >= kPromptCeilingTokens;
}

void TurnRunner::LoadStudio(Transaction& transaction, Turn& turn) const {
    turn.settings = LoadAssistantSettings(transaction, *parts_.secrets);
    turn.studioName = parts_.context->StudioName(Studio(transaction));
    turn.timeZone = parts_.context->StudioTimeZone(Studio(transaction));
}

int64_t TurnRunner::StartConversation(Transaction& transaction) {
    Turn turn;
    LoadStudio(transaction, turn);
    const ToolSet tools =
        MakeToolSet(parts_, transaction, person_, std::make_shared<PageState>(), turn.settings);
    const std::string systemJson = SystemJson({RulesText(turn.studioName),
        parts_.context->KnowledgeText(Studio(transaction), person_)},
        parts_.context->SharedText(person_.tier, person_.permissions));
    const std::string systemHash = Aws::Sha256Hex(systemJson);
    TableHelpers::AssistantPromptSnapshots(parts_.database)
        .SaveSnapshot(transaction, tools.Hash(), systemHash, tools.ToolsJson(), systemJson);
    const int64_t id = TableHelpers::AssistantConversations(parts_.database)
        .AddConversation(transaction, person_.id, TierName(person_.tier), tools.Hash(), systemHash);
    Limits(turn).RecordConversation(transaction, person_.tier);
    return id;
}

void TurnRunner::LoadConversation(Transaction& transaction, Turn& turn) const {
    const KeyValueTable conversation = TableHelpers::AssistantConversations(parts_.database)
        .GetConversation(transaction, turn.conversationId);
    const KeyValueTable snapshot = TableHelpers::AssistantPromptSnapshots(parts_.database)
        .GetSnapshot(transaction, Column(conversation, DbSchema::kAssistantConversationsToolsHash),
            Column(conversation, DbSchema::kAssistantConversationsSystemHash));
    turn.toolsJson = Column(snapshot, DbSchema::kAssistantPromptSnapshotsToolsJson);
    turn.system = SystemBlocks(Column(snapshot, DbSchema::kAssistantPromptSnapshotsSystemJson));
    const KeyValueTableArray rows = TableHelpers::AssistantMessages(parts_.database)
        .GetMessages(transaction, turn.conversationId);
    turn.messages = MessagesFromRows(rows);
    turn.promptTokens = NextPromptTokens(rows, ToolTokens(turn.tools));
    turn.toolChanges = (turn.settings.pickTools && turn.tools.DeferredCount() > 0)
        || std::any_of(turn.messages.begin(), turn.messages.end(), [](const Claude::Message& message) {
               return message.role == Claude::Role::System && !ToolsAdded(message.contentJson).empty();
           });
    turn.nextPosition = rows.empty()
        ? 0 : std::stoi(Column(rows.back(), DbSchema::kAssistantMessagesPosition)) + 1;
}

int64_t TurnRunner::Add(Transaction& transaction, Turn& turn, std::string_view role,
    const std::string& contentJson, const std::string& displayText,
    const Claude::Response* response) {
    TableHelpers::NewAssistantMessage message;
    message.conversationId = turn.conversationId;
    message.position = turn.nextPosition++;
    message.role = role;
    message.contentJson = contentJson;
    message.displayText = displayText;
    if (response != nullptr) {
        message.inputTokens = response->usage.inputTokens;
        message.outputTokens = response->usage.outputTokens;
        message.cacheReadTokens = response->usage.cacheReadTokens;
        message.cacheWrite5mTokens = response->usage.cacheWrite5mTokens;
        message.cacheWrite1hTokens = response->usage.cacheWrite1hTokens;
        message.costMicros = Claude::CostMicros(response->usage, parts_.prices);
        message.stopReason = response->stopReasonText;
    }
    return TableHelpers::AssistantMessages(parts_.database).AddMessage(transaction, message);
}

std::vector<ToolResultText> TurnRunner::SettleUnanswered(
    Transaction& transaction, int64_t conversationId, const KeyValueTableArray& rows) const {
    TableHelpers::AssistantActions actions(parts_.database);
    // Normally there's one at most. The studio's lock keeps a Confirm pressed at
    // the same moment from taking it; were one lost anyway, that turn is running.
    for (const KeyValueTable& action : actions.GetPendingActions(transaction, conversationId)) {
        const bool expired = std::stoll(Column(action, DbSchema::kAssistantActionsCreatedUs))
            + kCardLifeUs <= NowUs(transaction);
        if (!actions.Decide(transaction, std::stoll(Column(action, DbSchema::kAssistantActionsId)),
                expired ? DbSchema::kAssistantActionsStatusExpired
                        : DbSchema::kAssistantActionsStatusCancelled)) {
            throw Stop{StillAnswering()};
        }
    }
    std::vector<ToolResultText> results;
    for (const std::string& toolUseId : UnansweredToolUses(rows)) {
        const KeyValueTableArray found = DbCrud::GetRowsByValuesWithOrderBy(
            transaction, parts_.database, DbSchema::kAssistantActionsTable,
            {{std::string(DbSchema::kAssistantActionsConversationId), StringFromInt(conversationId)},
                {std::string(DbSchema::kAssistantActionsToolUseId), toolUseId}},
            DbSchema::kAssistantActionsId, /*asc=*/true);
        const std::string status =
            found.empty() ? "" : Column(found.front(), DbSchema::kAssistantActionsStatus);
        std::string text;
        if (status == DbSchema::kAssistantActionsStatusCancelled) {
            text = NotRun("The person wrote something else instead of answering the card, which "
                          "cancelled it. Nothing was changed.");
        } else if (status == DbSchema::kAssistantActionsStatusExpired) {
            text = NotRun("The card expired before the person answered it. Nothing was changed.");
        } else if (status == DbSchema::kAssistantActionsStatusDone
            || status == DbSchema::kAssistantActionsStatusFailed) {
            text = Column(found.front(), DbSchema::kAssistantActionsResultJson);
        } else {
            text = NotRun("It isn't known whether this finished. Look it up before saying so.");
        }
        results.push_back({toolUseId, text, false});
    }
    return results;
}

void TurnRunner::NoteAskedAgain(Transaction& transaction, const Turn& turn,
    const KeyValueTableArray& rows, const std::string& text) const {
    // A visitor's conversation begins with a message that isn't theirs, with no words to show.
    const bool startsConversation = std::all_of(rows.begin(), rows.end(), [](const KeyValueTable& row) {
        return Column(row, DbSchema::kAssistantMessagesDisplayText).empty();
    });
    const std::string here = StringFromInt(turn.conversationId);
    // The newest first, so it's the last answer that is noted.
    for (const KeyValueTable& earlier : TableHelpers::AssistantReads().GetWordsSince(
             transaction, person_.id, NowUs(transaction) - kAskedAgainWithinUs)) {
        const std::string& conversationId = Column(earlier, DbSchema::kAssistantMessagesConversationId);
        if ((startsConversation || conversationId == here)
            && SameQuestion(Column(earlier, DbSchema::kAssistantMessagesDisplayText), text)) {
            TableHelpers::AssistantConversationTroubles().AddTrouble(
                transaction, std::stoll(conversationId), DbSchema::kAssistantTroubleAskedAgain);
            return;
        }
    }
}

TurnReply TurnRunner::AnswerMessage(
    int64_t conversationId, const std::string& text, const PageContext& page) {
    Turn turn;
    std::optional<TurnReply> refused;
    try {
        parts_.transactions->RunInTransaction([&](Transaction& transaction) {
            AssistantLimits::LockStudio(transaction);
            TableHelpers::AssistantConversations conversations(parts_.database);
            const KeyValueTable conversation = conversations.GetConversation(transaction, conversationId);
            if (conversation.empty()
                || Column(conversation, DbSchema::kAssistantConversationsPersonId)
                    != StringFromInt(person_.id)) {
                throw Stop{Only(TurnReply::Outcome::NotFound)};
            }
            LoadStudio(transaction, turn);
            AssistantLimits limits = Limits(turn);
            // Before a new conversation is made for a message that can't be sent.
            // Returned rather than thrown: what it tells the admins is kept.
            if (TurnDecision early = limits.CheckMessage(transaction, person_.tier, person_.id);
                !early.Allowed()) {
                refused = Limited(std::move(early));
                return;
            }
            turn.tools = MakeToolSet(parts_, transaction, person_,
                std::make_shared<PageState>(PageState{page.route}), turn.settings);
            turn.conversationId = conversationId;
            const bool open = Column(conversation, DbSchema::kAssistantConversationsStatus)
                == DbSchema::kAssistantConversationsStatusOpen;
            const bool full = open
                && IsFull(parts_, transaction, conversationId, turn.tools, turn.timeZone, text, page);
            if (!open || full
                || Column(conversation, DbSchema::kAssistantConversationsToolsHash)
                    != turn.tools.Hash()) {
                // Its card, if one is waiting, goes with it.
                SettleUnanswered(transaction, conversationId, {});
                if (open) {
                    conversations.SetStatus(transaction, conversationId,
                        full ? DbSchema::kAssistantConversationsStatusCapped
                             : DbSchema::kAssistantConversationsStatusEnded);
                }
                turn.conversationId = StartConversation(transaction);
                turn.reply.newConversation = true;
            }
            const TurnDecision decision =
                limits.StartTurn(transaction, person_.tier, person_.id, turn.conversationId);
            if (!decision.Allowed()) throw Stop{Limited(decision)};
            turn.startedUs = decision.startedUs;
            turn.unanswered = decision;
            turn.reply.messagesLeft = decision.messagesLeft;

            const KeyValueTableArray rows = TableHelpers::AssistantMessages(parts_.database)
                .GetMessages(transaction, turn.conversationId);
            turn.nextPosition = rows.empty()
                ? 0 : std::stoi(Column(rows.back(), DbSchema::kAssistantMessagesPosition)) + 1;
            NoteAskedAgain(transaction, turn, rows, text);
            // A server that stopped mid-turn left words nobody answered. The API
            // takes no user message straight after a system one.
            if (!rows.empty()
                && Column(rows.back(), DbSchema::kAssistantMessagesRole)
                    == DbSchema::kAssistantMessagesRoleSystem) {
                Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
                    TextContent({kNeverFinished}), kNeverFinished);
            }
            Add(transaction, turn, DbSchema::kAssistantMessagesRoleUser,
                UserContent(SettleUnanswered(transaction, turn.conversationId, rows), text), text);
            // One message, as the API takes only one in a place.
            std::vector<std::string> notices;
            if (rows.empty()) {
                notices.push_back(AboutPersonText(
                    person_, parts_.context->PersonFacts(Studio(transaction), person_)));
            }
            notices.push_back(TurnNoticeText(
                NowUs(transaction), turn.timeZone, page, decision.messagesLeft));
            turn.whoAndWhere = WhoAndWhereText(person_.tier, NowUs(transaction), turn.timeZone, page);
            turn.noticeId = Add(transaction, turn, DbSchema::kAssistantMessagesRoleSystem, TextContent(notices), "");
            LoadConversation(transaction, turn);
        });
    } catch (const Stop& stop) {
        return stop.reply;
    }
    if (refused) return *refused;
    return RunGuarded(turn);
}

TurnReply TurnRunner::AnswerCard(int64_t actionId, bool confirm, const PageContext& page) {
    Turn turn;
    KeyValueTable action;
    bool expired = false;
    try {
        parts_.transactions->RunInTransaction([&](Transaction& transaction) {
            // Before anything is read: a message sent at the same moment either
            // cancels the card first, or finds this turn running.
            AssistantLimits::LockStudio(transaction);
            TableHelpers::AssistantActions actions(parts_.database);
            TableHelpers::AssistantConversations conversations(parts_.database);
            action = actions.GetAction(transaction, actionId);
            if (action.empty()
                || Column(action, DbSchema::kAssistantActionsPersonId) != StringFromInt(person_.id)) {
                throw Stop{Only(TurnReply::Outcome::NotFound)};
            }
            if (Column(action, DbSchema::kAssistantActionsStatus)
                != DbSchema::kAssistantActionsStatusPending) {
                throw Stop{Only(TurnReply::Outcome::CardAnswered)};
            }
            const int64_t nowUs = NowUs(transaction);
            if (conversations.HasTurnStartedSince(transaction, person_.id, nowUs - kStaleTurnUs)) {
                throw Stop{StillAnswering()};
            }
            expired = std::stoll(Column(action, DbSchema::kAssistantActionsCreatedUs)) + kCardLifeUs
                <= nowUs;
            // Only one answer moves it on, so a double-pressed Confirm runs once.
            if (!actions.Decide(transaction, actionId,
                    expired   ? DbSchema::kAssistantActionsStatusExpired
                    : confirm ? DbSchema::kAssistantActionsStatusConfirmed
                              : DbSchema::kAssistantActionsStatusCancelled)) {
                throw Stop{Only(TurnReply::Outcome::CardAnswered)};
            }
            if (expired) return;
            turn.conversationId = std::stoll(Column(action, DbSchema::kAssistantActionsConversationId));
            LoadStudio(transaction, turn);
            turn.tools = MakeToolSet(parts_, transaction, person_,
                std::make_shared<PageState>(PageState{page.route}), turn.settings);
            turn.whoAndWhere = WhoAndWhereText(person_.tier, nowUs, turn.timeZone, page);
            LoadConversation(transaction, turn);
            turn.reply.conversationOver =
                Column(conversations.GetConversation(transaction, turn.conversationId),
                    DbSchema::kAssistantConversationsStatus)
                != DbSchema::kAssistantConversationsStatusOpen;
            turn.startedUs = nowUs;
            conversations.StartTurn(transaction, turn.conversationId, nowUs);
        });
    } catch (const Stop& stop) {
        return stop.reply;
    }
    if (expired) return Only(TurnReply::Outcome::CardExpired);

    ToolOutcome outcome = ToolOutcome::Result(Json::Value(Json::JsonObject{
        {"cancelled", true}, {"message", "The person pressed Cancel. Nothing was changed."}}));
    if (confirm) {
        // `tools` was made just now from the permissions the person has now.
        const AssistantTool* tool =
            turn.tools.Find(Column(action, DbSchema::kAssistantActionsToolName));
        outcome = tool != nullptr && tool->kind == ToolKind::Confirm
            ? Call(*tool, tool->run, Column(action, DbSchema::kAssistantActionsInputJson))
            : NoSuchTool();
        const bool refused = outcome.kind == ToolOutcome::Kind::Refused;
        turn.reply.cardStatus = refused ? DbSchema::kAssistantActionsStatusFailed
                                        : DbSchema::kAssistantActionsStatusDone;
        if (refused) turn.reply.cardMessage = outcome.content["message"].Get<std::string>();
        else turn.reply.steps.push_back(tool->stepLabel);
        if (outcome.kind == ToolOutcome::Kind::BrowserAction) {
            turn.reply.actions.push_back(outcome.action);
        }
    } else {
        turn.reply.cardStatus = DbSchema::kAssistantActionsStatusCancelled;
    }

    const ToolResultText result =
        ResultFor(Column(action, DbSchema::kAssistantActionsToolUseId), outcome);
    return RunGuarded(turn, [&](Transaction& transaction) {
        if (confirm) {
            TableHelpers::AssistantActions(parts_.database)
                .SetResult(transaction, actionId, turn.reply.cardStatus, result.text);
            Limits(turn).RecordToolCall(transaction, Column(action, DbSchema::kAssistantActionsToolName),
                outcome.kind == ToolOutcome::Kind::Refused);
        }
        int64_t room = kPromptCeilingTokens - turn.promptTokens;
        Add(transaction, turn, DbSchema::kAssistantMessagesRoleUser,
            UserContent({ThatFits(result, room)}, ""), "");
        LoadConversation(transaction, turn);
    });
}

TurnReply TurnRunner::RunGuarded(
    Turn& turn, const std::function<void(Transaction&)>& first) {
    turn.reply.conversationId = turn.conversationId;
    try {
        if (first) parts_.transactions->RunInTransaction(first);
        Loop(turn);
    } catch (...) {
        // Otherwise the person hears "Still answering" until the turn is stale.
        try {
            parts_.transactions->RunInTransaction([&](Transaction& transaction) {
                TakeBackUnanswered(transaction, turn);
                Finish(transaction, turn);
            });
        } catch (const std::exception& e) {
            LogError() << "[assistant] event=finish_failed error=\"" << e.what() << "\"\n";
        }
        throw;
    }
    return std::move(turn.reply);
}

void TurnRunner::RecordCall(Transaction& transaction, const Turn& turn,
    const Claude::Response& response, int64_t costMicros) {
    Limits(turn).RecordModelCall(transaction, person_.tier, turn.conversationId, response.usage,
        costMicros, response.stopReason == Claude::StopReason::Refusal);
}

void TurnRunner::Finish(Transaction& transaction, Turn& turn) {
    for (std::string_view trouble : turn.troubles) {
        TableHelpers::AssistantConversationTroubles().AddTrouble(
            transaction, turn.conversationId, trouble);
    }
    Limits(turn).FinishTurn(transaction, turn.conversationId, turn.startedUs);
}

void TurnRunner::TakeBackUnanswered(Transaction& transaction, const Turn& turn) {
    if (turn.unanswered) {
        Limits(turn).UncountTurn(transaction, person_.tier, person_.id, *turn.unanswered);
    }
}

void TurnRunner::EndWith(Turn& turn, const std::string& words, const Claude::Response* response) {
    const std::string& text = turn.held ? *turn.held : words;
    if (turn.held) turn.troubles.resize(turn.troublesBefore);
    // The model was told that what it said is part of the reply, so it is here too.
    turn.reply.text = turn.held ? text : Joined(turn.said, text);
    const bool gotNothing = response == nullptr && turn.reply.actions.empty() && !turn.held;
    if (gotNothing && turn.unanswered) {
        turn.reply.messagesLeft = turn.unanswered->messagesLeft + 1;
    }
    parts_.transactions->RunInTransaction([&](Transaction& transaction) {
        if (turn.held) TakeBackSaid(transaction, turn);
        turn.reply.messageId = Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
            TextContent({text}), text, response);
        if (response != nullptr) {
            RecordCall(transaction, turn, *response, Claude::CostMicros(response->usage, parts_.prices));
        } else if (gotNothing) {
            TakeBackUnanswered(transaction, turn);
        }
        if (turn.reply.conversationOver) {
            TableHelpers::AssistantConversations(parts_.database).SetStatus(transaction,
                turn.conversationId,
                response != nullptr && response->stopReason == Claude::StopReason::Refusal
                    ? DbSchema::kAssistantConversationsStatusEnded
                    : DbSchema::kAssistantConversationsStatusCapped);
        }
        Finish(transaction, turn);
    });
}

void TurnRunner::TakeBackSaid(Transaction& transaction, Turn& turn) {
    TableHelpers::AssistantMessages messages(parts_.database);
    for (int64_t id : turn.saidMessageIds) messages.HideWords(transaction, id);
    turn.said.clear();
    turn.saidMessageId = 0;
    turn.saidMessageIds.clear();
}

std::vector<std::string> TurnRunner::SecondLookFinds(Turn& turn, const std::string& answer,
    std::vector<Claude::Message> unsent, const std::string& card) {
    const auto start = parts_.steadyNow();
    if (!turn.settings.secondLook || turn.secondLooked || IsBlank(answer)
        || start + kLongestSecondLook + kTimeToPutRight >= deadline_) {
        return {};
    }
    SecondLook look;
    look.studioName = turn.studioName;
    // Not the house rules, which are about how to write.
    look.knowledge = KnowledgeIn(turn.system);
    for (const AssistantTool& tool : turn.tools.Tools()) look.toolNames.push_back(tool.name);
    look.messages = turn.messages;
    for (Claude::Message& message : unsent) look.messages.push_back(std::move(message));
    look.card = card;
    look.answer = answer;
    Claude::MessagesRequest request = SecondLookRequest(look);
    request.deadline = start + kLongestSecondLook;
    request.userProfileId = turn.settings.userProfileId;
    request.userId = UserId();
    const Claude::SendResult sent = parts_.claude->Send(request);
    if (!sent.Ok()) {
        LogWarning() << "[assistant] event=second_look_failed failure=\"" << Claude::FailureText(sent.failure)
                     << "\" conversation=" << turn.conversationId << "\n";
        return {};
    }
    parts_.transactions->RunInTransaction([&](Transaction& transaction) {
        RecordCall(transaction, turn, *sent.response,
            Claude::CostMicros(sent.response->usage, parts_.prices));
    });
    std::vector<std::string> found;
    if (sent.response->stopReason == Claude::StopReason::EndTurn) found = NotHeld(sent.response->text);
    LogInfo() << "[assistant] event=second_look conversation=" << turn.conversationId
              << " found=" << found.size() << " card=" << (card.empty() ? 0 : 1) << " ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(parts_.steadyNow() - start).count()
              << "\n";
    return found;
}

void TurnRunner::PutRight(Turn& turn, const Claude::Response& response, const std::string& answer,
    const std::string& why, const std::vector<std::string>& tools) {
    turn.held = answer;
    turn.troublesBefore = turn.troubles.size();
    parts_.transactions->RunInTransaction([&](Transaction& transaction) {
        TakeBackSaid(transaction, turn);
        Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
            IsBlank(response.text) ? TextContent({kDone}) : response.contentJson, "", &response);
        Add(transaction, turn, DbSchema::kAssistantMessagesRoleUser,
            UserContent({}, why), "");
        if (!tools.empty()) {
            Add(transaction, turn, DbSchema::kAssistantMessagesRoleSystem, WithTools("", tools), "");
        }
        RecordCall(transaction, turn, response, Claude::CostMicros(response.usage, parts_.prices));
        LoadConversation(transaction, turn);
    });
    turn.lookedUpSince = false;
}

void TurnRunner::AskForWords(Turn& turn, const Claude::Response& response) {
    const Claude::Role last = turn.messages.back().role;
    const std::string ask = turn.said.empty() ? kSayIt : kSayTheRest;
    parts_.transactions->RunInTransaction([&](Transaction& transaction) {
        if (last == Claude::Role::User) {
            // After tools' results.
            Add(transaction, turn, DbSchema::kAssistantMessagesRoleSystem, TextContent({ask}), "");
        } else {
            if (last == Claude::Role::System) {
                Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
                    TextContent({kWroteNothing}), "", &response);
            }
            Add(transaction, turn, DbSchema::kAssistantMessagesRoleUser,
                UserContent({}, kFromTheWebsite + ask), "");
        }
        RecordCall(transaction, turn, response, Claude::CostMicros(response.usage, parts_.prices));
        LoadConversation(transaction, turn);
    });
}

std::vector<std::string> TurnRunner::ToolsThatFit(
    const Turn& turn, const std::set<std::string>& loaded, int64_t used,
    const std::set<std::string>& areas, size_t& leftOut) const {
    if (used == 0) {
        // Nothing has been counted yet.
        size_t bytes = turn.toolsJson.size();
        for (const std::string& name : turn.tools.Deferred()) {
            if (loaded.count(name) == 0) bytes -= turn.tools.DefinitionBytes(name);
        }
        for (const Claude::SystemBlock& block : turn.system) bytes += block.text.size();
        for (const Claude::Message& message : turn.messages) bytes += message.contentJson.size();
        used = LikelyTokens(bytes);
    }
    // At the ceiling a request goes without any tools, and the new ones need room
    // for what they return.
    int64_t room = kPromptCeilingTokens - kLookupRoomTokens - used;
    const auto toolTokens = ToolTokens(turn.tools);
    std::vector<std::string> names;
    std::set<std::string> seen;
    for (const AssistantTool& first : turn.tools.Tools()) {
        const std::string area = turn.tools.AreaOf(first.name);
        if (!turn.tools.IsDeferred(first.name) || (!areas.empty() && areas.count(area) == 0)
            || !seen.insert(area).second) {
            continue;
        }
        std::vector<std::string> ofArea;
        int64_t tokens = 0;
        for (const AssistantTool& tool : turn.tools.Tools()) {
            if (!turn.tools.IsDeferred(tool.name) || turn.tools.AreaOf(tool.name) != area
                || loaded.count(tool.name) > 0) {
                continue;
            }
            ofArea.push_back(tool.name);
            tokens += toolTokens(tool.name);
        }
        if (tokens > room) {
            leftOut += ofArea.size();
            continue;
        }
        room -= tokens;
        names.insert(names.end(), ofArea.begin(), ofArea.end());
    }
    return names;
}

std::vector<std::string> TurnRunner::PickTools(
    Turn& turn, const std::string& answer, const Claude::Response* response) {
    const bool again = response != nullptr;
    std::set<std::string> loaded = LoadedTools(turn.messages);
    int64_t used = turn.promptTokens;
    if (again) {
        // It isn't in the chat yet, and what its own searches found is loaded with it.
        loaded.insert(response->toolsFound.begin(), response->toolsFound.end());
        used = response->usage.PromptTokens() + response->usage.outputTokens;
    }
    // A card's answer may come after the person's tools changed, and the API refuses a
    // tool that the conversation's own list doesn't have.
    if (!turn.settings.pickTools || turn.tools.ToolsJson() != turn.toolsJson
        || std::all_of(turn.tools.Deferred().begin(), turn.tools.Deferred().end(),
            [&](const std::string& name) { return loaded.count(name) > 0; })) {
        return {};
    }
    const auto start = parts_.steadyNow();
    std::string result = "no_time";
    std::set<std::string> areas;
    bool picked = false;
    if (start + kLongestPick + kTimeToPutRight < deadline_) {
        Claude::MessagesRequest request =
            PickToolsRequest(turn.tools, {turn.whoAndWhere, turn.messages, answer});
        request.deadline = start + kLongestPick;
        request.userProfileId = turn.settings.userProfileId;
        request.userId = UserId();
        const Claude::SendResult sent = parts_.claude->Send(request);
        if (sent.Ok()) {
            parts_.transactions->RunInTransaction([&](Transaction& transaction) {
                RecordCall(transaction, turn, *sent.response,
                    Claude::CostMicros(sent.response->usage, parts_.prices));
            });
            const std::set<std::string> names = PickedTools(sent.response->text, turn.tools);
            picked = !names.empty();
            result = picked ? "picked" : "none_known";
            for (const std::string& name : names) {
                // An answer written with the tool that is named had what it needed.
                if (turn.tools.IsDeferred(name) && !(again && loaded.count(name) > 0)) {
                    areas.insert(turn.tools.AreaOf(name));
                }
            }
        } else {
            result = Claude::FailureText(sent.failure);
        }
    }
    size_t leftOut = 0;
    std::vector<std::string> names;
    // An answer that is there already stands when nothing better is known.
    if (picked ? !areas.empty() : !again) names = ToolsThatFit(turn, loaded, used, areas, leftOut);
    LogInfo() << "[assistant] event=pick_tools conversation=" << turn.conversationId << " again="
              << (again ? 1 : 0) << " result=" << result << " tools=" << turn.tools.Tools().size()
              << " areas=" << (picked ? WithCommas(areas) : again ? "" : "all") << " added=" << names.size()
              << " left_out=" << leftOut << " ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(parts_.steadyNow() - start).count()
              << "\n";
    return names;
}

void TurnRunner::Loop(Turn& turn) {
    // Only for the person's own message: a card's answer has the tools it came from.
    if (turn.noticeId != 0) {
        if (const std::vector<std::string> tools = PickTools(turn); !tools.empty()) {
            parts_.transactions->RunInTransaction([&](Transaction& transaction) {
                TableHelpers::AssistantMessages(parts_.database).ReplaceContent(
                    transaction, turn.noticeId, WithTools(turn.messages.back().contentJson, tools));
                LoadConversation(transaction, turn);
            });
        }
    }
    int toolCalls = 0;
    const std::string userId = UserId();
    bool askedForWords = false;
    const auto outOfTime = [&] {
        turn.troubles.push_back(DbSchema::kAssistantTroubleOutOfTime);
        EndWith(turn, kNoTime);
    };
    for (int call = 1;; ++call) {
        if (parts_.steadyNow() + kShortestCall >= deadline_) return outOfTime();

        // The last call the caps allow is for an answer, not another tool. Only an
        // answer that came back empty gets one more, for its words.
        const bool outOfSteps = call >= kMostModelCalls || toolCalls >= kMostToolCalls;
        const bool outOfRoom = turn.promptTokens >= kPromptCeilingTokens;
        const bool answerNow = outOfSteps || outOfRoom || askedForWords;
        // A second try for words goes without tools whatever is left.
        if (outOfSteps && !askedForWords && !turn.held) {
            turn.troubles.push_back(DbSchema::kAssistantTroubleOutOfSteps);
        }
        if (outOfRoom && !askedForWords && !turn.held) turn.troubles.push_back(DbSchema::kAssistantTroubleLostTools);
        const auto tooManySteps = [&](const Claude::Response& response) {
            // Unless its tools were taken away, which is why it stopped. A second try
            // for words at the ceiling never had any.
            if (std::find(turn.troubles.begin(), turn.troubles.end(), DbSchema::kAssistantTroubleLostTools)
                == turn.troubles.end()) {
                turn.troubles.push_back(DbSchema::kAssistantTroubleOutOfSteps);
            }
            EndWith(turn, kTooManySteps, &response);
        };
        Claude::MessagesRequest request;
        request.toolsJson = turn.toolsJson;
        request.toolChoice = answerNow ? Claude::ToolChoice::None : Claude::ToolChoice::Auto;
        request.system = turn.system;
        request.messages = turn.messages;
        request.cacheConversation = true;
        request.toolChanges = turn.toolChanges;
        request.maxTokens = static_cast<int>(ReplyTokensFor(turn.promptTokens));
        request.deadline = deadline_;
        request.userProfileId = turn.settings.userProfileId;
        request.userId = userId;
        const Claude::SendResult sent = parts_.claude->Send(request);
        if (!sent.Ok()) {
            LogError() << "[assistant] event=model_failed failure=\"" << Claude::FailureText(sent.failure)
                       << "\" status=" << sent.statusCode << " request_id=" << sent.requestId
                       << " attempts=" << sent.attempts << " conversation=" << turn.conversationId << "\n";
            const bool late = sent.failure == Claude::Failure::DeadlinePassed
                || parts_.steadyNow() + kShortestCall >= deadline_;
            if (late) return outOfTime();
            return EndWith(turn, kUnavailable);
        }
        const Claude::Response& response = *sent.response;
        if (response.toolSearches > 0) {
            // Which tools are found, and which never are, says whose description
            // needs better words.
            LogInfo() << "[assistant] event=tool_search conversation=" << turn.conversationId
                      << " searches=" << response.toolSearches << " found="
                      << WithCommas(response.toolsFound) << "\n";
        }
        if (response.usage.PromptTokens() > kLongestConversationTokens) {
            turn.reply.conversationOver = true;
        }

        // Words the person has already are stored for the model alone, or the chat
        // would show them twice when it's loaded again.
        const bool again = SaidAlready(turn.said, response.text);
        const std::string shown = again || IsBlank(response.text) ? "" : response.text;

        switch (response.stopReason) {
        case Claude::StopReason::Refusal:
            // Claude keeps refusing while the refused words are in the history,
            // so the next message starts without them.
            turn.reply.conversationOver = true;
            return EndWith(turn, "I can only help with " + turn.studioName + " and this website.",
                &response);
        case Claude::StopReason::MaxTokens:
            // Cut short, so what came may not be fit to send back: only its words.
            turn.troubles.push_back(DbSchema::kAssistantTroubleTooLong);
            return EndWith(turn,
                IsBlank(response.text) ? kNoRoom : response.text + "\n\n" + kNoRoom, &response);
        case Claude::StopReason::PauseTurn:
            // Claude's own tools need another call to go on.
            if (answerNow || response.blocks.empty()) return tooManySteps(response);
            parts_.transactions->RunInTransaction([&](Transaction& transaction) {
                Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
                    response.contentJson, shown, &response);
                RecordCall(transaction, turn, response,
                    Claude::CostMicros(response.usage, parts_.prices));
                LoadConversation(transaction, turn);
            });
            continue;
        case Claude::StopReason::ToolUse:
            if (answerNow || response.toolCalls.empty()) return tooManySteps(response);
            break;
        default:
            const bool blank = IsBlank(response.text);
            if (blank && turn.held && turn.said.empty()) return EndWith(turn, *turn.held, &response);
            if (blank && (turn.said.empty() || turn.lookedUpSince)) {
                if (!askedForWords) {
                    askedForWords = true;
                    AskForWords(turn, response);
                    continue;
                }
                LogWarning() << "[assistant] event=no_words conversation=" << turn.conversationId
                             << " calls=" << call << " prompt_tokens=" << response.usage.PromptTokens()
                             << "\n";
                turn.troubles.push_back(DbSchema::kAssistantTroubleNoWords);
                const bool didSomething = !turn.reply.actions.empty()
                    || turn.reply.cardStatus == DbSchema::kAssistantActionsStatusDone;
                return EndWith(turn, didSomething ? kDidButNoWords : kNoWords, &response);
            }
            const std::string answer = Joined(turn.said, response.text);
            // Only while the model could still use a tool and then answer.
            if (!turn.pickedAgain && !answerNow && call + 1 < kMostModelCalls && SaysItCant(answer)) {
                turn.pickedAgain = true;
                if (const std::vector<std::string> tools = PickTools(turn, answer, &response);
                    !tools.empty()) {
                    PutRight(turn, response, answer, std::string(kNowHasMoreTools), tools);
                    continue;
                }
            }
            if (const std::vector<std::string> notHeld = SecondLookFinds(turn, answer); !notHeld.empty()) {
                turn.secondLooked = true;
                PutRight(turn, response, answer, PutRightText(notHeld));
                continue;
            }
            turn.reply.text = answer;
            parts_.transactions->RunInTransaction([&](Transaction& transaction) {
                // An empty answer can't be sent back, and what was said is stored already.
                const int64_t messageId = Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
                    blank ? TextContent({kDone}) : response.contentJson, shown, &response);
                turn.reply.messageId = blank || again ? turn.saidMessageId : messageId;
                RecordCall(transaction, turn, response,
                    Claude::CostMicros(response.usage, parts_.prices));
                if (turn.reply.conversationOver) {
                    TableHelpers::AssistantConversations(parts_.database).SetStatus(transaction,
                        turn.conversationId, DbSchema::kAssistantConversationsStatusCapped);
                }
                Finish(transaction, turn);
            });
            return;
        }

        const ToolsRun run = RunTools(turn, response, toolCalls);
        const bool saidWhileActing = run.onlyActed && !IsBlank(response.text);
        const std::string note = !saidWhileActing ? ""
            : run.pageRefused                      ? std::string(kAlreadySaid) + kOneDidNothing
                                                   : kAlreadySaid;
        // Beside a card the words can't be written again, as the card waits for its
        // answer. Words that don't hold are left out, and the card says what it does.
        bool leaveOutWords = false;
        if (run.cardCall != nullptr) {
            leaveOutWords = !SecondLookFinds(turn, Joined(turn.said, response.text),
                {{Claude::Role::Assistant, response.contentJson},
                    {Claude::Role::User, UserContent(run.results, "")}}, run.card.ToString()).empty();
        }
        // The calls and their results together, so a server that stops in
        // between leaves nothing half said.
        parts_.transactions->RunInTransaction([&](Transaction& transaction) {
            const int64_t storedId = Add(transaction, turn, DbSchema::kAssistantMessagesRoleAssistant,
                response.contentJson, leaveOutWords ? "" : shown, &response);
            if (leaveOutWords) TakeBackSaid(transaction, turn);
            const int64_t messageId = again ? turn.saidMessageId : storedId;
            if (!run.results.empty()) {
                Add(transaction, turn, DbSchema::kAssistantMessagesRoleUser,
                    UserContent(run.results, note), "");
            }
            RecordCall(transaction, turn, response, Claude::CostMicros(response.usage, parts_.prices));
            for (const auto& [name, refused] : run.used) {
                Limits(turn).RecordToolCall(transaction, name, refused);
            }
            if (run.cardCall != nullptr) {
                TableHelpers::AssistantActions actions(parts_.database);
                TurnReply::Card card;
                card.actionId = actions.AddPendingAction(transaction, turn.conversationId, person_.id,
                    run.cardCall->id, run.cardCall->name, run.cardCall->inputJson, run.card.ToString());
                card.card = run.card;
                card.expiresUs = kCardLifeUs
                    + std::stoll(Column(actions.GetAction(transaction, card.actionId),
                        DbSchema::kAssistantActionsCreatedUs));
                turn.reply.card = std::move(card);
                turn.reply.messageId = leaveOutWords ? storedId : messageId;
                turn.reply.text = leaveOutWords ? "" : Joined(turn.said, response.text);
                if (turn.reply.conversationOver) {
                    TableHelpers::AssistantConversations(parts_.database).SetStatus(transaction,
                        turn.conversationId, DbSchema::kAssistantConversationsStatusCapped);
                }
                Finish(transaction, turn);
            } else {
                if (saidWhileActing) {
                    turn.said = Joined(turn.said, response.text);
                    turn.saidMessageId = messageId;
                    turn.saidMessageIds.push_back(messageId);
                    turn.lookedUpSince = false;
                } else if (!run.onlyActed) {
                    turn.lookedUpSince = true;
                }
                LoadConversation(transaction, turn);
            }
        });
        if (run.cardCall != nullptr) return;
    }
}

TurnRunner::ToolsRun TurnRunner::RunTools(
    Turn& turn, const Claude::Response& response, int& toolCalls) {
    ToolsRun run;
    size_t acted = 0;
    int64_t room = kPromptCeilingTokens - response.usage.PromptTokens() - response.usage.outputTokens;
    for (const Claude::ToolCall& call : response.toolCalls) {
        const AssistantTool* tool = turn.tools.Find(call.name);
        // Words beside a page tool are the answer whether or not the page opened.
        const bool forPage = tool != nullptr && tool->kind == ToolKind::Page;
        const auto skip = [&](std::string_view why) {
            run.results.push_back({call.id, NotRun(why), true});
            if (forPage) {
                ++acted;
                run.pageRefused = true;
            }
        };
        if (run.cardCall != nullptr) {
            skip("A card is waiting for the person's answer. Ask for this after it, if it's still needed.");
            continue;
        }
        if (toolCalls >= kMostToolCalls) {
            skip("Too many tool calls for one message. Answer with what you have.");
            continue;
        }
        if (parts_.steadyNow() + kShortestCall >= deadline_) {
            skip("There was no time left.");
            continue;
        }
        ++toolCalls;
        if (tool == nullptr) {
            run.results.push_back(ResultFor(call.id, NoSuchTool()));
            continue;
        }
        const bool confirm = tool->kind == ToolKind::Confirm;
        ToolOutcome outcome = Call(*tool, confirm ? tool->buildCard : tool->run, call.inputJson);
        if (outcome.kind == ToolOutcome::Kind::PendingConfirm && !confirm) {
            LogError() << "[assistant] event=card_from_unconfirmed_tool tool=" << tool->name << "\n";
            outcome = ToolOutcome::Refused("failed", "Something went wrong on the website.");
        }
        if (outcome.kind == ToolOutcome::Kind::PendingConfirm) {
            // Nothing is done yet: it's counted when the person confirms.
            run.cardCall = &call;
            run.card = std::move(outcome.card);
            continue;
        }
        run.used.emplace_back(tool->name, outcome.kind == ToolOutcome::Kind::Refused);
        if (outcome.kind != ToolOutcome::Kind::Refused && !confirm) {
            turn.reply.steps.push_back(tool->stepLabel);
        }
        if (outcome.kind == ToolOutcome::Kind::BrowserAction) {
            turn.reply.actions.push_back(std::move(outcome.action));
            ++acted;
        } else if (forPage) {
            ++acted;
            run.pageRefused = true;
        }
        run.results.push_back(ThatFits(ResultFor(call.id, outcome), room));
    }
    run.onlyActed = acted == response.toolCalls.size();
    return run;
}

}  // namespace Assistant
