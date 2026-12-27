#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "business_logic/assistant/assistant_allowance.h"
#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/assistant/assistant_tier.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_person_usage_daily.h"
#include "sql_util/table_helpers/assistant_tool_usage_monthly.h"
#include "sql_util/table_helpers/assistant_usage_monthly.h"
#include "sql_util/table_helpers/assistant_visitor_usage_daily.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "util/claude/claude_messages.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// A turn that has run this long is taken to have died with its server.
inline constexpr int64_t kStaleTurnUs = 60LL * 1'000'000LL;

// A network address may send this many times what one visitor on it may, so a
// fresh browser there doesn't start over.
inline constexpr int64_t kVisitorAddressTimes = 3;

// How many times a day a visitor may start over for each message they may send,
// and an address have a new visitor. More could never be used, and each is rows
// that anybody signed out can make.
inline constexpr int64_t kVisitorStartsPerMessage = 2;

enum class Limit {
    None,
    StillAnswering,  // the person's last message
    PersonDay,
    PersonMonth,
    GroupMonth,
    Allowance,  // what the plan includes and the studio's charge limit allows
    Budget,
};

struct TurnDecision {
    // None: go ahead.
    Limit limit = Limit::None;
    // When the limit resets, and what to tell the person. 0 and empty when it
    // may go ahead; 0 for StillAnswering, which ends when the answer does.
    int64_t resetsUs = 0;
    std::string message;
    // For PersonDay and PersonMonth: it's what every visitor on the network
    // address sent together, not this one alone.
    bool wholeAddress = false;
    // How many more messages the nearest limit allows after this one. Set when
    // it may go ahead.
    int64_t messagesLeft = 0;
    // From StartTurn: hand it back to FinishTurn.
    int64_t startedUs = 0;
    // From StartTurn, for UncountTurn: what the message costs the studio, in
    // thousandths of a cent. 0 for one its plan includes.
    int64_t extraMillicents = 0;

    bool Allowed() const { return limit == Limit::None; }
};

// Who asked for a change, for the record of it.
struct ChangedBy {
    int64_t personId = 0;
    std::string ip;
    std::string userAgent;
};

struct ExtraChargeLimitChange {
    enum class Outcome {
        Changed,
        Same,         // it was that already; nothing is recorded
        NoAllowance,  // the studio pays for no extra messages
        NotALimit,    // out of range
        BelowUsed,    // the month's extra messages have cost more
    };
    Outcome outcome = Outcome::Changed;
    int64_t fromCents = 0;
    std::string problem;  // what to tell the admin when it's refused

    bool Refused() const { return !problem.empty(); }
};

// Helpdesk Phase 2: who may send the assistant another message, and what each
// has used. Per person per studio day, per person per studio month, the group's
// month and the studio's budget; the studio's settings say how much. For a studio
// with an allowance (Phase 11), the allowance and the most it will be charged for
// more take the budget's place, and the budget is only a safety net.
//
// Everything that changes a count first takes the studio's one lock, held until
// the transaction ends, so two messages at the same moment can't both be the
// last one. Keep those transactions short, and never open across a model call.
//
// A studio day and month are the studio's own: `timeZone` is its IANA name (the
// application knows it; empty means UTC).
//
// `personId` may also be a signed-out visitor, as TableHelpers::AskerIdOfVisitor
// writes them. They are counted by their cookie, and by the network address
// their row has: set it before asking.
class AssistantLimits {
public:
    AssistantLimits(DatabaseHelper databaseHelper, AssistantSettings settings, std::string timeZone,
        Secrets::SecretsHelperPtr secrets);
    AssistantLimits(const AssistantLimits&) = default;
    AssistantLimits& operator=(const AssistantLimits&) = default;
    ~AssistantLimits() = default;

    // Takes the studio's lock, held until the transaction ends. For one that
    // looks at whether a turn is running, or changes the assistant's rows, before
    // it calls anything here that takes it: call this first, so two of them wait
    // in line rather than for each other's rows.
    static void LockStudio(Transaction& transaction);

    // Whether the person could send a message now. Changes nothing, and
    // promises nothing: StartTurn decides.
    TurnDecision Check(Transaction& transaction, Tier tier, int64_t personId) const;

    // Check, for someone signed out who isn't a visitor yet: only what their
    // network address and the group have left.
    TurnDecision CheckAddress(Transaction& transaction, std::string_view addressKey) const;

    // Whether the address may have another new visitor today, and whether a
    // visitor may start another conversation. Both change nothing.
    TurnDecision CheckNewVisitor(Transaction& transaction, std::string_view addressKey) const;
    TurnDecision CheckNewConversation(Transaction& transaction, int64_t visitorAskerId) const;

    // Check, for a message that has been sent: a caller that turns it away
    // without going on to StartTurn tells the admins here what StartTurn's
    // refusal would have. Counts nothing and marks nothing. Commit the
    // transaction either way.
    TurnDecision CheckMessage(Transaction& transaction, Tier tier, int64_t personId);

    // Decides and, when it may go ahead, counts the message and marks the
    // conversation as being answered, before anything is answered. Tells the
    // admins when the group reaches 80 or 100 percent of its total. A refusal
    // counts nothing, but tells them of a total or budget that was set below
    // what the month has used: commit the transaction either way.
    TurnDecision StartTurn(
        Transaction& transaction, Tier tier, int64_t personId, int64_t conversationId);

    // The turn is over, however it ended. Does nothing when a newer turn has
    // started since.
    void FinishTurn(Transaction& transaction, int64_t conversationId, int64_t startedUs);

    // Takes back what StartTurn counted, for a message nothing answered: it uses
    // none of the person's messages and none of the studio's, and isn't charged
    // for. Once at most for each decision.
    void UncountTurn(
        Transaction& transaction, Tier tier, int64_t personId, const TurnDecision& decision);

    // Sets the most the studio will be charged this month and every month for
    // messages beyond its allowance, and records who did. Raising it wakes the
    // assistant at once. It can't go below what this month has already cost.
    ExtraChargeLimitChange ChangeExtraChargeLimit(
        Transaction& transaction, int64_t cents, const ChangedBy& by);

    // Counts a new conversation.
    void RecordConversation(Transaction& transaction, Tier tier);

    // Adds one model call to the conversation and the month. Tells the admins
    // when the studio reaches 80 or 100 percent of its budget. `refused`: Claude
    // wouldn't answer.
    void RecordModelCall(
        Transaction& transaction, Tier tier, int64_t conversationId,
        const Claude::Usage& usage, int64_t costMicros, bool refused);

    // Counts one call of a tool. `refused`: the site said no. A confirm tool's
    // card isn't a call: it's counted once, when the person confirms it.
    void RecordToolCall(Transaction& transaction, std::string_view toolName, bool refused);

private:
    // Now, and the studio's day and month it falls in.
    struct Moment {
        int64_t nowUs = 0;
        int64_t dayDateUs = 0;
        int64_t todayUs = 0;      // when the studio's day started
        int64_t monthDateUs = 0;
        int64_t tomorrowUs = 0;   // when the studio's next day starts
        int64_t nextMonthUs = 0;  // when its next month does
    };
    Moment Now(Transaction& transaction) const;
    Moment MomentAt(int64_t timeUs) const;
    // std::nullopt for a studio with no allowance.
    std::optional<AllowanceUse> Allowance(
        Transaction& transaction, const Moment& moment, int64_t messages) const;
    // What counts against someone: their own messages, and a visitor's address's.
    struct Sent {
        int64_t day = 0;
        int64_t month = 0;
        int64_t addressDay = 0;
        int64_t addressMonth = 0;
    };
    Sent SentBy(Transaction& transaction, const Moment& moment, int64_t personId) const;
    Sent SentFrom(
        Transaction& transaction, const Moment& moment, std::string_view addressKey) const;
    void CountMessage(
        Transaction& transaction, const Moment& moment, Tier tier, int64_t personId);
    void UncountMessage(
        Transaction& transaction, const Moment& moment, Tier tier, int64_t personId);
    TurnDecision CheckAt(
        Transaction& transaction, const Moment& moment, Tier tier, int64_t personId) const;
    TurnDecision CheckSent(
        Transaction& transaction, const Moment& moment, Tier tier, const Sent& sent) const;
    void AlertGroup(Transaction& transaction, const Moment& moment, Tier tier);
    void AlertAllowance(Transaction& transaction, const Moment& moment);
    void AlertBudget(Transaction& transaction, const Moment& moment, Tier tier);

    DatabaseHelper databaseHelper_;
    AssistantSettings settings_;
    std::string timeZone_;
    Secrets::SecretsHelperPtr secrets_;
    TableHelpers::AssistantConversations conversations_;
    TableHelpers::AssistantUsageMonthly usageMonthly_;
    TableHelpers::AssistantToolUsageMonthly toolUsageMonthly_;
    TableHelpers::AssistantPersonUsageDaily personUsageDaily_;
    TableHelpers::AssistantVisitors visitors_;
    TableHelpers::AssistantVisitorUsageDaily visitorUsageDaily_;
};

}  // namespace Assistant
