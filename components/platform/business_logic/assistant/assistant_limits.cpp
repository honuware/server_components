#include "business_logic/assistant/assistant_limits.h"

#include <algorithm>
#include <stdexcept>
#include <utility>
#include <vector>

#include "business_logic/assistant/assistant_amounts.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/auth_events.h"
#include "sql_util/table_helpers/admin_alerts.h"
#include "sql_util/table_helpers/auth_events.h"
#include "util/date_time_util.h"
#include "util/json_value.h"
#include "util/logging.h"
#include "util/secrets/secret_keys.h"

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

constexpr const char* kResting =
    "The helpdesk is resting for the rest of the month. More on the 1st.";

TurnDecision Refuse(
    Limit limit, int64_t resetsUs, std::string message, bool wholeAddress = false) {
    TurnDecision decision;
    decision.wholeAddress = wholeAddress;
    decision.limit = limit;
    decision.resetsUs = resetsUs;
    decision.message = std::move(message);
    return decision;
}

}  // namespace

AssistantLimits::AssistantLimits(
    DatabaseHelper databaseHelper, AssistantSettings settings, std::string timeZone,
    Secrets::SecretsHelperPtr secrets)
    : databaseHelper_(databaseHelper),
      settings_(std::move(settings)),
      timeZone_(std::move(timeZone)),
      secrets_(std::move(secrets)),
      conversations_(databaseHelper),
      usageMonthly_(databaseHelper),
      toolUsageMonthly_(databaseHelper),
      personUsageDaily_(databaseHelper),
      visitors_(databaseHelper),
      visitorUsageDaily_(databaseHelper) {
    if (!secrets_) {
        throw std::invalid_argument("AssistantLimits needs the studio's secrets");
    }
}

void AssistantLimits::LockStudio(Transaction& transaction) {
    TakeLock(transaction);
}

AssistantLimits::Moment AssistantLimits::Now(Transaction& transaction) const {
    return MomentAt(std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()")));
}

AssistantLimits::Moment AssistantLimits::MomentAt(int64_t timeUs) const {
    Moment moment;
    moment.nowUs = timeUs;
    // Date tokens, not instants, so stepping a day or a month is exact across
    // daylight-saving changes; only the resets are turned back into instants.
    moment.dayDateUs = DateTimeUtil::LocalDateTokenUs(moment.nowUs, timeZone_);
    moment.todayUs = DateTimeUtil::CalendarDateWallClockToUs(moment.dayDateUs, 0, timeZone_);
    moment.monthDateUs = DateTimeUtil::StartOfContainingMonthUs(moment.dayDateUs);
    moment.tomorrowUs = DateTimeUtil::CalendarDateWallClockToUs(moment.dayDateUs + kDayUs, 0, timeZone_);
    moment.nextMonthUs = DateTimeUtil::CalendarDateWallClockToUs(
        DateTimeUtil::EndOfContainingMonthUs(moment.dayDateUs), 0, timeZone_);
    return moment;
}

std::optional<AllowanceUse> AssistantLimits::Allowance(
    Transaction& transaction, const Moment& moment, int64_t messages) const {
    if (settings_.allowance.includedMessages == 0) {
        return std::nullopt;
    }
    return UseOfAllowance(settings_.allowance,
        ExtraUsage::Load(transaction, *secrets_).Get(moment.monthDateUs), messages);
}

TurnDecision AssistantLimits::Check(Transaction& transaction, Tier tier, int64_t personId) const {
    return CheckAt(transaction, Now(transaction), tier, personId);
}

TurnDecision AssistantLimits::CheckAddress(
    Transaction& transaction, std::string_view addressKey) const {
    const Moment moment = Now(transaction);
    return CheckSent(transaction, moment, Tier::Visitor, SentFrom(transaction, moment, addressKey));
}

TurnDecision AssistantLimits::CheckNewVisitor(
    Transaction& transaction, std::string_view addressKey) const {
    const Moment moment = Now(transaction);
    const int64_t most = settings_.For(Tier::Visitor).dailyMessages * kVisitorAddressTimes
        * kVisitorStartsPerMessage;
    // One made in the day's first microsecond is today's.
    if (visitors_.CountNewSince(transaction, addressKey, moment.todayUs - 1) >= most) {
        return Refuse(Limit::PersonDay, moment.tomorrowUs,
                      "Too many people have started a chat from this network today. More tomorrow.",
                      /*wholeAddress=*/true);
    }
    return {};
}

TurnDecision AssistantLimits::CheckNewConversation(
    Transaction& transaction, int64_t visitorAskerId) const {
    const Moment moment = Now(transaction);
    const int64_t most = settings_.For(Tier::Visitor).dailyMessages * kVisitorStartsPerMessage;
    if (conversations_.CountStartedSince(transaction, visitorAskerId, moment.todayUs - 1) >= most) {
        return Refuse(Limit::PersonDay, moment.tomorrowUs,
                      "You've started too many chats today. More tomorrow.");
    }
    return {};
}

TurnDecision AssistantLimits::CheckMessage(
    Transaction& transaction, Tier tier, int64_t personId) {
    TurnDecision decision = Check(transaction, tier, personId);
    if (!decision.Allowed()) {
        TakeLock(transaction);
        settings_.allowance = LoadAllowanceSettings(transaction, *secrets_);
        const Moment moment = Now(transaction);
        AlertBudget(transaction, moment, tier);
        AlertAllowance(transaction, moment);
        AlertGroup(transaction, moment, tier);
    }
    return decision;
}

AssistantLimits::Sent AssistantLimits::SentFrom(
    Transaction& transaction, const Moment& moment, std::string_view addressKey) const {
    const TableHelpers::AssistantVisitorUsageDaily::Counts counts = visitorUsageDaily_.GetCounts(
        transaction, DbSchema::kAssistantVisitorUsageDailyByAddress, addressKey,
        moment.dayDateUs, moment.monthDateUs);
    Sent sent;
    sent.addressDay = counts.day;
    sent.addressMonth = counts.month;
    return sent;
}

AssistantLimits::Sent AssistantLimits::SentBy(
    Transaction& transaction, const Moment& moment, int64_t personId) const {
    if (!TableHelpers::IsVisitorAsker(personId)) {
        const TableHelpers::AssistantPersonUsageDaily::Counts counts = personUsageDaily_.GetCounts(
            transaction, personId, moment.dayDateUs, moment.monthDateUs);
        return Sent{ .day = counts.day, .month = counts.month };
    }
    const KeyValueTable visitor =
        visitors_.GetVisitor(transaction, TableHelpers::VisitorIdOfAsker(personId));
    Sent sent = SentFrom(transaction, moment,
                         visitor.at(std::string(DbSchema::kAssistantVisitorsAddressKey)));
    const TableHelpers::AssistantVisitorUsageDaily::Counts counts = visitorUsageDaily_.GetCounts(
        transaction, DbSchema::kAssistantVisitorUsageDailyByBrowser,
        visitor.at(std::string(DbSchema::kAssistantVisitorsVisitorKey)),
        moment.dayDateUs, moment.monthDateUs);
    sent.day = counts.day;
    sent.month = counts.month;
    return sent;
}

void AssistantLimits::CountMessage(
    Transaction& transaction, const Moment& moment, Tier tier, int64_t personId) {
    if (!TableHelpers::IsVisitorAsker(personId)) {
        personUsageDaily_.AddMessage(transaction, personId, moment.dayDateUs, TierName(tier));
        return;
    }
    const KeyValueTable visitor =
        visitors_.GetVisitor(transaction, TableHelpers::VisitorIdOfAsker(personId));
    visitorUsageDaily_.AddMessage(
        transaction, DbSchema::kAssistantVisitorUsageDailyByBrowser,
        visitor.at(std::string(DbSchema::kAssistantVisitorsVisitorKey)), moment.dayDateUs);
    visitorUsageDaily_.AddMessage(
        transaction, DbSchema::kAssistantVisitorUsageDailyByAddress,
        visitor.at(std::string(DbSchema::kAssistantVisitorsAddressKey)), moment.dayDateUs);
}

void AssistantLimits::UncountMessage(
    Transaction& transaction, const Moment& moment, Tier tier, int64_t personId) {
    if (!TableHelpers::IsVisitorAsker(personId)) {
        personUsageDaily_.RemoveMessage(transaction, personId, moment.dayDateUs, TierName(tier));
        return;
    }
    const KeyValueTable visitor =
        visitors_.GetVisitor(transaction, TableHelpers::VisitorIdOfAsker(personId));
    visitorUsageDaily_.RemoveMessage(
        transaction, DbSchema::kAssistantVisitorUsageDailyByBrowser,
        visitor.at(std::string(DbSchema::kAssistantVisitorsVisitorKey)), moment.dayDateUs);
    visitorUsageDaily_.RemoveMessage(
        transaction, DbSchema::kAssistantVisitorUsageDailyByAddress,
        visitor.at(std::string(DbSchema::kAssistantVisitorsAddressKey)), moment.dayDateUs);
}

TurnDecision AssistantLimits::CheckAt(
    Transaction& transaction, const Moment& moment, Tier tier, int64_t personId) const {
    if (conversations_.HasTurnStartedSince(transaction, personId, moment.nowUs - kStaleTurnUs)) {
        return Refuse(Limit::StillAnswering, 0, "Still answering your last message.");
    }
    return CheckSent(transaction, moment, tier, SentBy(transaction, moment, personId));
}

TurnDecision AssistantLimits::CheckSent(
    Transaction& transaction, const Moment& moment, Tier tier, const Sent& sent) const {
    // The limits that last longest come first: "More tomorrow" would be wrong
    // for someone who has also used up their month.
    const TableHelpers::AssistantUsageMonthly::StudioMonth month =
        usageMonthly_.GetStudioMonth(transaction, moment.monthDateUs);
    const std::optional<AllowanceUse> allowance = Allowance(transaction, moment, month.messages);
    const int64_t budgetCents = allowance ? allowance->budgetCents : settings_.monthlyBudgetCents;
    if (month.costMicros >= budgetCents * kMicrosPerCent) {
        return Refuse(Limit::Budget, moment.nextMonthUs, kResting);
    }
    if (allowance && allowance->Left() == 0) {
        return Refuse(Limit::Allowance, moment.nextMonthUs, kResting);
    }

    const TierSettings& limits = settings_.For(tier);
    const int64_t addressDaily = limits.dailyMessages * kVisitorAddressTimes;
    // Only a visitor's address has sent anything, so these hold nobody else.
    int64_t left = std::min(limits.dailyMessages - sent.day, addressDaily - sent.addressDay);
    if (allowance) {
        left = std::min(left, allowance->Left());
    }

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
        const int64_t addressMonthly = *limits.monthlyMessages * kVisitorAddressTimes;
        if (sent.addressMonth >= addressMonthly) {
            return Refuse(Limit::PersonMonth, moment.nextMonthUs,
                          "People on this network have sent this month's "
                              + std::to_string(addressMonthly) + " messages. More on the 1st.",
                          /*wholeAddress=*/true);
        }
        left = std::min({left, monthLeft, addressMonthly - sent.addressMonth});
    }
    if (sent.day >= limits.dailyMessages) {
        return Refuse(Limit::PersonDay, moment.tomorrowUs,
                      "You've sent today's " + std::to_string(limits.dailyMessages)
                          + " messages. More tomorrow.");
    }
    if (sent.addressDay >= addressDaily) {
        return Refuse(Limit::PersonDay, moment.tomorrowUs,
                      "People on this network have sent today's " + std::to_string(addressDaily)
                          + " messages. More tomorrow.", /*wholeAddress=*/true);
    }

    TurnDecision decision;
    decision.messagesLeft = left - 1;
    return decision;
}

TurnDecision AssistantLimits::StartTurn(
    Transaction& transaction, Tier tier, int64_t personId, int64_t conversationId) {
    TakeLock(transaction);
    // Read after the lock: a turn may have waited for it past midnight, or while
    // an admin lowered the most the studio will be charged.
    settings_.allowance = LoadAllowanceSettings(transaction, *secrets_);
    const Moment moment = Now(transaction);
    TurnDecision decision = CheckAt(transaction, moment, tier, personId);
    if (!decision.Allowed()) {
        // A total or budget set at or below what the month has used is reached
        // without a message or a model call to notice it.
        AlertBudget(transaction, moment, tier);
        AlertAllowance(transaction, moment);
        AlertGroup(transaction, moment, tier);
        return decision;
    }
    const std::optional<AllowanceUse> allowance = Allowance(transaction, moment,
        usageMonthly_.GetStudioMonth(transaction, moment.monthDateUs).messages);
    if (allowance && allowance->includedLeft == 0) {
        // CheckAt found room for one more at this price within the limit.
        decision.extraMillicents = settings_.allowance.extraPriceCentsPerThousand;
        ExtraUsage extra = ExtraUsage::Load(transaction, *secrets_);
        ExtraMonth month = extra.Get(moment.monthDateUs);
        ++month.messages;
        month.chargeMillicents += decision.extraMillicents;
        extra.Set(moment.monthDateUs, month);
        extra.Save(transaction, *secrets_);
    }
    CountMessage(transaction, moment, tier, personId);
    TableHelpers::AssistantUsage usage;
    usage.messages = 1;
    usageMonthly_.Add(transaction, moment.monthDateUs, TierName(tier), usage);
    conversations_.StartTurn(transaction, conversationId, moment.nowUs);
    decision.startedUs = moment.nowUs;
    AlertAllowance(transaction, moment);
    AlertGroup(transaction, moment, tier);
    return decision;
}

void AssistantLimits::FinishTurn(
    Transaction& transaction, int64_t conversationId, int64_t startedUs) {
    conversations_.FinishTurn(transaction, conversationId, startedUs);
}

void AssistantLimits::UncountTurn(
    Transaction& transaction, Tier tier, int64_t personId, const TurnDecision& decision) {
    TakeLock(transaction);
    // The day and month it was counted in, which may be over.
    const Moment moment = MomentAt(decision.startedUs);
    UncountMessage(transaction, moment, tier, personId);
    TableHelpers::AssistantUsage usage;
    usage.messages = -1;
    usageMonthly_.Add(transaction, moment.monthDateUs, TierName(tier), usage);
    if (decision.extraMillicents > 0) {
        ExtraUsage extra = ExtraUsage::Load(transaction, *secrets_);
        ExtraMonth month = extra.Get(moment.monthDateUs);
        --month.messages;
        month.chargeMillicents -= decision.extraMillicents;
        extra.Set(moment.monthDateUs, month);
        extra.Save(transaction, *secrets_);
    }
}

ExtraChargeLimitChange AssistantLimits::ChangeExtraChargeLimit(
    Transaction& transaction, int64_t cents, const ChangedBy& by) {
    using Outcome = ExtraChargeLimitChange::Outcome;
    // The same lock the messages are counted under, so none is counted against
    // the old limit while this looks at what they've cost.
    TakeLock(transaction);
    settings_.allowance = LoadAllowanceSettings(transaction, *secrets_);
    ExtraChargeLimitChange change;
    change.fromCents = settings_.allowance.extraChargeLimitCents;
    const auto refuse = [&](Outcome outcome, std::string problem) {
        change.outcome = outcome;
        change.problem = std::move(problem);
        return change;
    };
    if (settings_.allowance.includedMessages == 0) {
        return refuse(Outcome::NoAllowance, "This studio isn't charged for extra messages.");
    }
    if (!AssistantPlatformSettingProblem(
             Secrets::kAssistantExtraChargeLimitCents, std::to_string(cents)).empty()) {
        return refuse(Outcome::NotALimit, "Choose an amount from 0.00 to 1,000.00 USD.");
    }
    const ExtraMonth month =
        ExtraUsage::Load(transaction, *secrets_).Get(Now(transaction).monthDateUs);
    if (cents * kMillicentsPerCent < month.chargeMillicents) {
        // Rounded up: the amount it names is one the limit can be.
        const int64_t used =
            (month.chargeMillicents + kMillicentsPerCent - 1) / kMillicentsPerCent;
        return refuse(Outcome::BelowUsed, "You've used " + Usd(used)
            + " of extra messages this month, so the limit can't go below that until the 1st.");
    }
    if (cents == change.fromCents) {
        change.outcome = Outcome::Same;
        return change;
    }
    secrets_->AddSecret(
        transaction, Secrets::kAssistantExtraChargeLimitCents, std::to_string(cents));
    settings_.allowance.extraChargeLimitCents = cents;
    TableHelpers::AuthEvents(databaseHelper_).RecordEvent(transaction,
        DbSchema::kAuthEventsKindAssistantExtraChargeLimitChanged, by.personId, by.ip, by.userAgent,
        Json::Value(Json::JsonObject{
            { "from_cents", change.fromCents }, { "to_cents", cents } }).ToString());
    return change;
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

void AssistantLimits::AlertAllowance(Transaction& transaction, const Moment& moment) {
    const std::optional<AllowanceUse> use = Allowance(transaction, moment,
        usageMonthly_.GetStudioMonth(transaction, moment.monthDateUs).messages);
    if (!use) {
        return;
    }
    const AllowanceSettings& allowance = settings_.allowance;
    ExtraUsage extra = ExtraUsage::Load(transaction, *secrets_);
    ExtraMonth month = extra.Get(moment.monthDateUs);
    const std::string until = DateTimeUtil::FormatDateFromMicroseconds(moment.nextMonthUs, timeZone_);
    const std::string limit = Usd(allowance.extraChargeLimitCents);
    // Not whether any were bought: the limit may be used up, and the allowance
    // raised since.
    const bool pays = use->extraLeft > 0;
    const std::string how = allowance.extraChargeLimitCents > 0
        ? "raise your limit of " + limit + " a month for extra messages."
        : "set the most you'll pay for extra messages.";
    std::vector<std::string> alerts;

    const AlertDue included = DueAlert(use->includedUsed, allowance.includedMessages,
        month.includedAlert80, month.includedAlert100);
    const std::string price = Usd(allowance.extraPriceCentsPerThousand) + " per 1,000";
    if (included == AlertDue::At80) {
        month.includedAlert80 = allowance.includedMessages;
        alerts.push_back("Helpdesk: 80 percent of the " + WithCommas(allowance.includedMessages)
            + " messages your plan includes this month are used. "
            + (pays ? "After them, extra messages cost " + price + ", up to your limit of " + limit
                      + " a month."
                    : "After them, it rests for everyone until " + until
                      + ". To keep it awake, " + how));
    } else if (included == AlertDue::At100) {
        month.includedAlert100 = allowance.includedMessages;
        alerts.push_back("Helpdesk: the " + WithCommas(allowance.includedMessages)
            + " messages your plan includes this month are used. "
            + (pays ? "Extra messages now cost " + price + ", up to your limit of " + limit
                      + " a month."
                    : "It rests for everyone until " + until
                      + ". To wake it now, " + how));
    }

    if (month.chargeMillicents > 0) {
        // Full once it can't buy another message, which may leave a few cents.
        const int64_t total = allowance.extraChargeLimitCents * kMillicentsPerCent;
        const bool full = use->Left() == 0;
        const AlertDue due = DueAlert(full ? total : std::min(month.chargeMillicents, total - 1),
            total, month.limitAlert80Cents * kMillicentsPerCent,
            month.limitAlert100Cents * kMillicentsPerCent);
        if (due == AlertDue::At80) {
            month.limitAlert80Cents = allowance.extraChargeLimitCents;
            alerts.push_back("Helpdesk: extra messages have used 80 percent of your limit of " + limit
                + " for this month. When they reach it, it rests for everyone until " + until + ".");
        } else if (due == AlertDue::At100) {
            month.limitAlert100Cents = allowance.extraChargeLimitCents;
            alerts.push_back("Helpdesk: extra messages have reached your limit of " + limit
                + " for this month. It rests for everyone until " + until
                + ". Raise the limit to wake it now.");
        }
    }

    if (alerts.empty()) {
        return;
    }
    for (const std::string& alert : alerts) {
        TableHelpers::AdminAlerts(databaseHelper_).AddAdminAlert(transaction, alert);
    }
    extra.Set(moment.monthDateUs, month);
    extra.Save(transaction, *secrets_);
}

void AssistantLimits::AlertBudget(Transaction& transaction, const Moment& moment, Tier tier) {
    const TableHelpers::AssistantUsageMonthly::StudioMonth month =
        usageMonthly_.GetStudioMonth(transaction, moment.monthDateUs);
    const std::optional<AllowanceUse> allowance = Allowance(transaction, moment, month.messages);
    const int64_t budgetCents = allowance ? allowance->budgetCents : settings_.monthlyBudgetCents;
    const AlertDue due = DueAlert(
        month.costMicros, budgetCents * kMicrosPerCent,
        month.budgetAlert80Cents * kMicrosPerCent, month.budgetAlert100Cents * kMicrosPerCent);
    if (due == AlertDue::None) {
        return;
    }
    const bool full = due == AlertDue::At100;
    if (allowance && !full) {
        return;  // the studio doesn't see this budget
    }
    if (allowance) {
        LogError() << "[assistant] event=safety_net_reached budget_cents=" << budgetCents
                   << " (the month's messages cost far more than they should)\n";
    }
    const std::string until = DateTimeUtil::FormatDateFromMicroseconds(moment.nextMonthUs, timeZone_);
    TableHelpers::AdminAlerts(databaseHelper_).AddAdminAlert(
        transaction,
        allowance ? "Helpdesk: something is wrong with it, so it rests for everyone until " + until
                 + ". You aren't charged for this. Ask the platform team to look into it."
        : full ? "Helpdesk: this month's budget of " + Usd(budgetCents) + " is used up. It rests for "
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
