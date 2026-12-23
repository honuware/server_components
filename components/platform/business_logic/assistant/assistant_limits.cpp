#include "business_logic/assistant/assistant_limits.h"

#include <algorithm>
#include <utility>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/admin_alerts.h"
#include "util/date_time_util.h"

namespace Assistant {

namespace {

constexpr int64_t kDayUs = 24LL * 3'600LL * 1'000'000LL;
constexpr int64_t kMicrosPerCent = 10'000;  // millionths of a dollar

// An advisory lock, not a row lock: the month's row may not exist yet. The
// database is the studio's own, so one name is one studio.
constexpr std::string_view kSqlLock =
    "SELECT pg_advisory_xact_lock(hashtextextended('assistant_limits', 0))::text";

void TakeLock(Transaction& transaction) {
    transaction.RunSqlStatementReturningOneValue(kSqlLock);
}

std::string Usd(int64_t cents) {
    const std::string remainder = std::to_string(cents % 100);
    return std::to_string(cents / 100) + (remainder.size() < 2 ? ".0" : ".") + remainder + " USD";
}

std::string_view GroupName(Tier tier) {
    switch (tier) {
        case Tier::Visitor: return "visitors";
        case Tier::Member: return "members";
        case Tier::Staff: return "staff";
        case Tier::Admin: return "admins";
    }
    return "";
}

enum class AlertDue { None, At80, At100 };

// Whether `used` has reached 80 or 100 percent of `total` and nobody has been
// told so yet. sent80 and sent100 are the totals each was last sent for this
// month: a total raised since then is a new one to warn about, a lowered one
// isn't. A jump past both sends only the second.
AlertDue DueAlert(int64_t used, int64_t total, int64_t sent80, int64_t sent100) {
    if (used >= total) {
        return sent100 < total ? AlertDue::At100 : AlertDue::None;
    }
    return used * 100 >= total * 80 && sent80 < total ? AlertDue::At80 : AlertDue::None;
}

TurnDecision Refuse(Limit limit, int64_t resetsUs, std::string message) {
    TurnDecision decision;
    decision.limit = limit;
    decision.resetsUs = resetsUs;
    decision.message = std::move(message);
    return decision;
}

}  // namespace

AssistantLimits::AssistantLimits(
    DatabaseHelper databaseHelper, AssistantSettings settings, std::string timeZone)
    : databaseHelper_(databaseHelper),
      settings_(std::move(settings)),
      timeZone_(std::move(timeZone)),
      conversations_(databaseHelper),
      usageMonthly_(databaseHelper),
      toolUsageMonthly_(databaseHelper),
      personUsageDaily_(databaseHelper) {
}

void AssistantLimits::LockStudio(Transaction& transaction) {
    TakeLock(transaction);
}

AssistantLimits::Moment AssistantLimits::Now(Transaction& transaction) const {
    Moment moment;
    moment.nowUs = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
    // Date tokens, not instants, so stepping a day or a month is exact across
    // daylight-saving changes; only the resets are turned back into instants.
    moment.dayDateUs = DateTimeUtil::LocalDateTokenUs(moment.nowUs, timeZone_);
    moment.monthDateUs = DateTimeUtil::StartOfContainingMonthUs(moment.dayDateUs);
    moment.tomorrowUs = DateTimeUtil::CalendarDateWallClockToUs(moment.dayDateUs + kDayUs, 0, timeZone_);
    moment.nextMonthUs = DateTimeUtil::CalendarDateWallClockToUs(
        DateTimeUtil::EndOfContainingMonthUs(moment.dayDateUs), 0, timeZone_);
    return moment;
}

TurnDecision AssistantLimits::Check(Transaction& transaction, Tier tier, int64_t personId) const {
    return CheckAt(transaction, Now(transaction), tier, personId);
}

TurnDecision AssistantLimits::CheckMessage(
    Transaction& transaction, Tier tier, int64_t personId) {
    TurnDecision decision = Check(transaction, tier, personId);
    if (!decision.Allowed()) {
        TakeLock(transaction);
        const Moment moment = Now(transaction);
        AlertBudget(transaction, moment, tier);
        AlertGroup(transaction, moment, tier);
    }
    return decision;
}

TurnDecision AssistantLimits::CheckAt(
    Transaction& transaction, const Moment& moment, Tier tier, int64_t personId) const {
    if (conversations_.HasTurnStartedSince(transaction, personId, moment.nowUs - kStaleTurnUs)) {
        return Refuse(Limit::StillAnswering, 0, "Still answering your last message.");
    }

    // The limits that last longest come first: "More tomorrow" would be wrong
    // for someone who has also used up their month.
    const int64_t spentMicros = usageMonthly_.GetStudioMonth(transaction, moment.monthDateUs).costMicros;
    if (spentMicros >= settings_.monthlyBudgetCents * kMicrosPerCent) {
        return Refuse(Limit::Budget, moment.nextMonthUs,
                      "The helpdesk is resting for the rest of the month. More on the 1st.");
    }

    const TierSettings& limits = settings_.For(tier);
    const TableHelpers::AssistantPersonUsageDaily::Counts sent =
        personUsageDaily_.GetCounts(transaction, personId, moment.dayDateUs, moment.monthDateUs);
    int64_t left = limits.dailyMessages - sent.day;

    if (limits.groupMonthlyMessages) {
        const int64_t groupLeft = *limits.groupMonthlyMessages
            - usageMonthly_.GetMessages(transaction, moment.monthDateUs, TierName(tier));
        if (groupLeft <= 0) {
            return Refuse(Limit::GroupMonth, moment.nextMonthUs,
                          "The helpdesk has answered all it can for "
                              + std::string(GroupName(tier)) + " this month. More on the 1st.");
        }
        left = std::min(left, groupLeft);
    }
    if (limits.monthlyMessages) {
        const int64_t monthLeft = *limits.monthlyMessages - sent.month;
        if (monthLeft <= 0) {
            return Refuse(Limit::PersonMonth, moment.nextMonthUs,
                          "You've sent this month's " + std::to_string(*limits.monthlyMessages)
                              + " messages. More on the 1st.");
        }
        left = std::min(left, monthLeft);
    }
    if (sent.day >= limits.dailyMessages) {
        return Refuse(Limit::PersonDay, moment.tomorrowUs,
                      "You've sent today's " + std::to_string(limits.dailyMessages)
                          + " messages. More tomorrow.");
    }

    TurnDecision decision;
    decision.messagesLeft = left - 1;
    return decision;
}

TurnDecision AssistantLimits::StartTurn(
    Transaction& transaction, Tier tier, int64_t personId, int64_t conversationId) {
    TakeLock(transaction);
    // Read after the lock: a turn may have waited for it past midnight.
    const Moment moment = Now(transaction);
    TurnDecision decision = CheckAt(transaction, moment, tier, personId);
    if (!decision.Allowed()) {
        // A total or budget set at or below what the month has used is reached
        // without a message or a model call to notice it.
        AlertBudget(transaction, moment, tier);
        AlertGroup(transaction, moment, tier);
        return decision;
    }
    personUsageDaily_.AddMessage(transaction, personId, moment.dayDateUs, TierName(tier));
    TableHelpers::AssistantUsage usage;
    usage.messages = 1;
    usageMonthly_.Add(transaction, moment.monthDateUs, TierName(tier), usage);
    conversations_.StartTurn(transaction, conversationId, moment.nowUs);
    decision.startedUs = moment.nowUs;
    AlertGroup(transaction, moment, tier);
    return decision;
}

void AssistantLimits::FinishTurn(
    Transaction& transaction, int64_t conversationId, int64_t startedUs) {
    conversations_.FinishTurn(transaction, conversationId, startedUs);
}

void AssistantLimits::RecordConversation(Transaction& transaction, Tier tier) {
    TakeLock(transaction);
    TableHelpers::AssistantUsage usage;
    usage.conversations = 1;
    usageMonthly_.Add(transaction, Now(transaction).monthDateUs, TierName(tier), usage);
}

void AssistantLimits::RecordModelCall(
    Transaction& transaction, Tier tier, int64_t conversationId,
    const Claude::Usage& usage, int64_t costMicros, bool refused) {
    TakeLock(transaction);
    const Moment moment = Now(transaction);
    conversations_.AddModelCall(transaction, conversationId, usage.PromptTokens(), costMicros);
    TableHelpers::AssistantUsage added;
    added.inputTokens = usage.inputTokens;
    added.outputTokens = usage.outputTokens;
    added.cacheReadTokens = usage.cacheReadTokens;
    added.cacheWrite5mTokens = usage.cacheWrite5mTokens;
    added.cacheWrite1hTokens = usage.cacheWrite1hTokens;
    added.costMicros = costMicros;
    added.refusals = refused ? 1 : 0;
    usageMonthly_.Add(transaction, moment.monthDateUs, TierName(tier), added);
    AlertBudget(transaction, moment, tier);
}

void AssistantLimits::RecordToolCall(
    Transaction& transaction, std::string_view toolName, bool refused) {
    TakeLock(transaction);
    toolUsageMonthly_.AddCall(transaction, Now(transaction).monthDateUs, toolName, refused);
}

void AssistantLimits::AlertGroup(Transaction& transaction, const Moment& moment, Tier tier) {
    const std::optional<int64_t> total = settings_.For(tier).groupMonthlyMessages;
    if (!total) {
        return;
    }
    const KeyValueTable month = usageMonthly_.GetMonth(transaction, moment.monthDateUs, TierName(tier));
    if (month.empty()) {
        return;
    }
    const auto number = [&](std::string_view column) { return std::stoll(month.at(std::string(column))); };
    const AlertDue due = DueAlert(
        number(DbSchema::kAssistantUsageMonthlyMessages), *total,
        number(DbSchema::kAssistantUsageMonthlyGroupAlert80Messages),
        number(DbSchema::kAssistantUsageMonthlyGroupAlert100Messages));
    if (due == AlertDue::None) {
        return;
    }
    const bool full = due == AlertDue::At100;
    const std::string group(GroupName(tier));
    const std::string until = DateTimeUtil::FormatDateFromMicroseconds(moment.nextMonthUs, timeZone_);
    TableHelpers::AdminAlerts(databaseHelper_).AddAdminAlert(
        transaction,
        full ? "Helpdesk: " + group + " have sent this month's " + std::to_string(*total)
                 + " messages. It rests for them until " + until
                 + "; everyone else can carry on. Raise their total to wake it now."
             : "Helpdesk: " + group + " have sent 80 percent of this month's " + std::to_string(*total)
                 + " messages. When they reach it, it rests for them until " + until + ".");
    usageMonthly_.SetAlertSent(
        transaction, moment.monthDateUs, TierName(tier),
        full ? DbSchema::kAssistantUsageMonthlyGroupAlert100Messages
             : DbSchema::kAssistantUsageMonthlyGroupAlert80Messages,
        *total);
}

void AssistantLimits::AlertBudget(Transaction& transaction, const Moment& moment, Tier tier) {
    const int64_t budgetCents = settings_.monthlyBudgetCents;
    const TableHelpers::AssistantUsageMonthly::StudioMonth month =
        usageMonthly_.GetStudioMonth(transaction, moment.monthDateUs);
    const AlertDue due = DueAlert(
        month.costMicros, budgetCents * kMicrosPerCent,
        month.budgetAlert80Cents * kMicrosPerCent, month.budgetAlert100Cents * kMicrosPerCent);
    if (due == AlertDue::None) {
        return;
    }
    const bool full = due == AlertDue::At100;
    const std::string until = DateTimeUtil::FormatDateFromMicroseconds(moment.nextMonthUs, timeZone_);
    TableHelpers::AdminAlerts(databaseHelper_).AddAdminAlert(
        transaction,
        full ? "Helpdesk: this month's budget of " + Usd(budgetCents) + " is used up. It rests for "
                 "everyone until " + until + ". Raise the budget to wake it now."
             : "Helpdesk: 80 percent of this month's budget of " + Usd(budgetCents)
                 + " is used. When it runs out, the helpdesk rests until " + until + ".");
    // The group refused may have done nothing this month, and so have no row.
    usageMonthly_.Add(transaction, moment.monthDateUs, TierName(tier), {});
    usageMonthly_.SetAlertSent(
        transaction, moment.monthDateUs, TierName(tier),
        full ? DbSchema::kAssistantUsageMonthlyBudgetAlert100Cents
             : DbSchema::kAssistantUsageMonthlyBudgetAlert80Cents,
        budgetCents);
}

}  // namespace Assistant
