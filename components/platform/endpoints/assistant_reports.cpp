#include "endpoints/assistant_reports.h"

#include <algorithm>
#include <charconv>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/assistant/assistant_allowance.h"
#include "business_logic/assistant/assistant_limit_mail.h"
#include "business_logic/assistant/assistant_limits.h"
#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/auth/proxy_trust.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/people.h"
#include "db_schema/role_assignments.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_reads.h"
#include "sql_util/table_helpers/assistant_tool_usage_monthly.h"
#include "sql_util/table_helpers/assistant_usage_monthly.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "util/claude/raw_json.h"
#include "util/date_time_util.h"
#include "util/error_codes.h"
#include "util/error_response.h"
#include "util/mail/mail_helper.h"
#include "util/mail/tenant_branding.h"
#include "util/thread_pool.h"

namespace Endpoints {

namespace {

using namespace Assistant;

constexpr int kMonthsBefore = 12;
constexpr int64_t kConversationsPerPage = 100;

crow::response JsonAnswer(Json::JsonObject json) {
    crow::response resp(200);
    resp.set_header("Content-Type", "application/json");
    resp.body = Json::Value(std::move(json)).ToString();
    return resp;
}

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

int64_t Number(const KeyValueTable& row, std::string_view name) {
    return std::stoll(Column(row, name));
}

Json::Value TextOrNull(const KeyValueTable& row, std::string_view name) {
    const auto found = row.find(std::string(name));
    return found == row.end() || found->second.empty() ? Json::Value(nullptr)
                                                       : Json::Value(found->second);
}

Json::Value NumberOrNull(const std::optional<int64_t>& number) {
    return number ? Json::Value(*number) : Json::Value(nullptr);
}

// Runs `answer` for an admin, in one transaction.
void ForAdmin(EndpointAuthHelper& helper, crow::response& resp,
    const std::function<void(Transaction&, const AssistantSettings&)>& answer) {
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        if (!helper.GetSession().IsLoggedIn()) {
            resp = ErrorResponse::NotAuthenticated("Login required");
        } else if (!helper.GetSession().IsAdmin(transaction)) {
            resp = ErrorResponse::NotAuthorized("Admin required");
        } else {
            answer(transaction, LoadAssistantSettings(transaction, *helper.GetSecretsHelper()));
        }
    });
}

// ForAdmin, and only while the studio shares flagged conversations. The setting
// is read with the conversations, so turning it off hides them at once.
void ForFlagged(EndpointAuthHelper& helper, crow::response& resp,
    const std::function<void(Transaction&)>& answer) {
    ForAdmin(helper, resp, [&](Transaction& transaction, const AssistantSettings& settings) {
        if (!settings.shareFlagged) {
            resp = ErrorResponse::Create(ErrorCodes::kNotAuthorized, "Not available", 403,
                "This studio doesn't share flagged conversations with its admins.",
                {{"code", "assistant_sharing_off"}});
            return;
        }
        answer(transaction);
    });
}

// ---- Usage ----

struct Totals {
    int64_t messages = 0;
    int64_t conversations = 0;
    int64_t refusals = 0;
    int64_t costMicros = 0;

    void Add(const Totals& other) {
        messages += other.messages;
        conversations += other.conversations;
        refusals += other.refusals;
        costMicros += other.costMicros;
    }
    Json::JsonObject ToJson() const {
        return {{"messages", messages}, {"conversations", conversations}, {"refusals", refusals},
            {"cost_micros", costMicros}};
    }
};

using TierTotals = std::map<std::string, Totals, std::less<>>;

Totals TotalsOf(const TierTotals& month, std::string_view tier) {
    const auto found = month.find(tier);
    return found == month.end() ? Totals{} : found->second;
}

constexpr int64_t kMicrosPerMillicent = 10;

void AddExtra(Json::JsonObject& json, const ExtraMonth& extra) {
    json["extra_messages"] = extra.messages;
    json["extra_charge_micros"] = extra.chargeMillicents * kMicrosPerMillicent;
    json["extra_charge_cents"] = extra.ChargeCents();
}

Json::Value AllowanceJson(const AllowanceSettings& settings, const ExtraMonth& extra,
    const TableHelpers::AssistantUsageMonthly::StudioMonth& studio) {
    const AllowanceUse use = UseOfAllowance(settings, extra, studio.messages);
    Json::JsonObject json{
        {"included_messages", settings.includedMessages},
        {"messages", studio.messages},
        {"included_used", use.includedUsed},
        {"included_left", use.includedLeft},
        {"extra_left", use.extraLeft},
        {"extra_price_cents_per_thousand", settings.extraPriceCentsPerThousand},
        {"extra_charge_limit_cents", settings.extraChargeLimitCents},
        {"extra_messages_at_limit", UseOfAllowance(settings, {}, 0).extraLeft},
        {"resting", use.Left() == 0 || studio.costMicros >= use.budgetCents * 10'000},
    };
    AddExtra(json, extra);
    return Json::Value(std::move(json));
}

Json::Value MonthJson(int64_t monthDateUs, const TierTotals& month, const ExtraMonth& extra) {
    Totals all;
    Json::JsonArray tiers;
    for (Tier tier : kTiers) {
        const Totals totals = TotalsOf(month, TierName(tier));
        all.Add(totals);
        Json::JsonObject json = totals.ToJson();
        json["tier"] = std::string(TierName(tier));
        tiers.push_back(Json::Value(std::move(json)));
    }
    Json::JsonObject json = all.ToJson();
    AddExtra(json, extra);
    json["month_date_us"] = monthDateUs;
    json["tiers"] = Json::Value(std::move(tiers));
    return Json::Value(std::move(json));
}

Json::Value GroupsJson(Transaction& transaction, const AssistantSettings& settings,
    int64_t monthDateUs, const TierTotals& month) {
    Json::JsonArray groups;
    for (Tier tier : kTiers) {
        const TierSettings& limits = settings.For(tier);
        std::optional<int64_t> peopleAtLimit;
        if (limits.monthlyMessages) {
            peopleAtLimit = TableHelpers::AssistantReads().CountPeopleAtLimit(
                transaction, monthDateUs, TierName(tier), *limits.monthlyMessages);
        }
        groups.push_back(Json::Value(Json::JsonObject{
            {"tier", std::string(TierName(tier))},
            {"enabled", limits.enabled},
            {"messages", TotalsOf(month, TierName(tier)).messages},
            {"group_monthly_messages", NumberOrNull(limits.groupMonthlyMessages)},
            {"monthly_messages", NumberOrNull(limits.monthlyMessages)},
            {"people_at_monthly_limit", NumberOrNull(peopleAtLimit)},
        }));
    }
    return Json::Value(std::move(groups));
}

// The most used first.
Json::Value ToolsJson(KeyValueTableArray rows) {
    std::sort(rows.begin(), rows.end(), [](const KeyValueTable& a, const KeyValueTable& b) {
        const int64_t callsA = Number(a, DbSchema::kAssistantToolUsageMonthlyCalls);
        const int64_t callsB = Number(b, DbSchema::kAssistantToolUsageMonthlyCalls);
        return callsA != callsB ? callsA > callsB
                                : Column(a, DbSchema::kAssistantToolUsageMonthlyToolName)
                                    < Column(b, DbSchema::kAssistantToolUsageMonthlyToolName);
    });
    Json::JsonArray tools;
    for (const KeyValueTable& row : rows) {
        tools.push_back(Json::Value(Json::JsonObject{
            {"name", Column(row, DbSchema::kAssistantToolUsageMonthlyToolName)},
            {"calls", Number(row, DbSchema::kAssistantToolUsageMonthlyCalls)},
            {"refusals", Number(row, DbSchema::kAssistantToolUsageMonthlyRefusals)},
        }));
    }
    return Json::Value(std::move(tools));
}

// Its months are the studio's own, as the limits' are. Without an assistant
// installed nothing was counted, and UTC does.
std::string StudioTimeZone(EndpointAuthHelper& helper, Transaction& transaction) {
    const auto context = helper.GetService<AssistantContextProvider>();
    return context ? context->StudioTimeZone(
                         {transaction, helper.GetDatabaseHelper(), *helper.GetSecretsHelper()})
                   : "";
}

// ---- The limit for extra messages ----

std::vector<::Mail::MailMessage> LimitMails(EndpointAuthHelper& helper, Transaction& transaction,
    const std::string& timeZone, int64_t fromCents, int64_t toCents) {
    const TableHelpers::People people(helper.GetDatabaseHelper());
    const auto nameOf = [](const KeyValueTable& person) {
        return Column(person, DbSchema::kPeopleFirstName) + " "
            + Column(person, DbSchema::kPeopleLastName);
    };
    const std::string changedBy =
        nameOf(people.GetPersonById(transaction, helper.GetSession().GetPersonId()));
    const int64_t nowUs = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
    const ::Mail::MailAddress sender =
        ::Mail::LoadSenderAddress(*helper.GetSecretsHelper(), transaction);
    const int64_t adminRole = Number(TableHelpers::Roles(helper.GetDatabaseHelper())
                                         .GetRole(transaction, DbSchema::kRoleNameAdmin),
        DbSchema::kRolesId);
    std::vector<::Mail::MailMessage> mails;
    for (const KeyValueTable& assignment :
         TableHelpers::RoleAssignments(helper.GetDatabaseHelper())
             .GetRoleAssignmentsForRole(transaction, adminRole)) {
        const KeyValueTable admin = people.GetPersonById(
            transaction, Number(assignment, DbSchema::kRoleAssignmentsPersonId));
        // The platform's support has the role too, and is nobody to write to.
        if (TableHelpers::IsSupportPersonEmail(Column(admin, DbSchema::kPeopleEmail))) continue;
        mails.push_back(MakeExtraChargeLimitMail(sender,
            {nameOf(admin), Column(admin, DbSchema::kPeopleEmail)}, changedBy, nowUs, timeZone,
            fromCents, toCents));
    }
    return mails;
}

// ---- Flagged ----

Json::JsonObject FlaggedJson(const KeyValueTable& row) {
    return {
        {"id", Number(row, DbSchema::kAssistantConversationsId)},
        {"tier", Column(row, DbSchema::kAssistantConversationsTier)},
        {"created_us", Number(row, DbSchema::kAssistantConversationsCreatedUs)},
        {"last_message_us", Number(row, DbSchema::kAssistantConversationsLastMessageUs)},
        {"flags", Number(row, "flags")},
    };
}

// ---- Went wrong ----

// By conversation, the tools each called, in the order it first did.
using ToolsByConversation = std::map<int64_t, std::vector<std::string>>;

// Only names the site has: a model can call one it made up, from what someone said.
ToolsByConversation ToolsOf(Transaction& transaction, const KeyValueTableArray& conversations) {
    const TableHelpers::AssistantReads reads;
    std::set<std::string> known;
    const KeyValueTableArray names = reads.GetToolNames(transaction);
    for (const KeyValueTable& row : names) {
        known.insert(Column(row, DbSchema::kAssistantToolUsageMonthlyToolName));
    }
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : conversations) {
        ids.push_back(Number(row, DbSchema::kAssistantConversationsId));
    }
    ToolsByConversation tools;
    const KeyValueTableArray replies = reads.GetRepliesWithCalls(transaction, ids);
    for (const KeyValueTable& reply : replies) {
        std::vector<std::string>& called =
            tools[Number(reply, DbSchema::kAssistantMessagesConversationId)];
        for (std::string& name : ToolsCalled(Column(reply, DbSchema::kAssistantMessagesContentJson))) {
            if (known.count(name) > 0 && std::find(called.begin(), called.end(), name) == called.end()) {
                called.push_back(std::move(name));
            }
        }
    }
    return tools;
}

Json::JsonObject TroubledJson(const KeyValueTable& row, const ToolsByConversation& tools) {
    std::vector<std::string> troubles;
    std::istringstream stored(Column(row, "troubles"));
    for (std::string trouble; std::getline(stored, trouble, ',');) troubles.push_back(trouble);
    if (Number(row, "flags") > 0) troubles.push_back("thumbs_down");
    const int64_t id = Number(row, DbSchema::kAssistantConversationsId);
    const auto called = tools.find(id);
    return {
        {"id", id},
        {"tier", Column(row, DbSchema::kAssistantConversationsTier)},
        {"created_us", Number(row, DbSchema::kAssistantConversationsCreatedUs)},
        {"last_message_us", Number(row, DbSchema::kAssistantConversationsLastMessageUs)},
        {"troubles", Json::Value(troubles)},
        {"tools", Json::Value(called == tools.end() ? std::vector<std::string>{} : called->second)},
        {"readable", Column(row, "readable") == "t"},
    };
}

// ---- A page of conversations, and one's messages ----

// The id to start after, 0 for the newest, or std::nullopt with `resp` set.
std::optional<int64_t> ReadBefore(const crow::request& req, crow::response& resp) {
    int64_t before = 0;
    if (const char* value = req.url_params.get("before")) {
        const std::string_view text(value);
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), before);
        if (error != std::errc() || end != text.data() + text.size() || before <= 0) {
            resp = ErrorResponse::ValidationError("It must be a conversation's id.", "before");
            return std::nullopt;
        }
    }
    return before;
}

// `rows` has one more than fits when there are more.
crow::response PageAnswer(const KeyValueTableArray& rows,
    const std::function<Json::JsonObject(const KeyValueTable&)>& toJson) {
    Json::JsonArray conversations;
    for (const KeyValueTable& row : rows) {
        if (static_cast<int64_t>(conversations.size()) == kConversationsPerPage) break;
        conversations.push_back(Json::Value(toJson(row)));
    }
    const bool more = rows.size() > conversations.size();
    return JsonAnswer({{"conversations", Json::Value(std::move(conversations))}, {"more", more}});
}

// What the person saw.
Json::Value MessagesJson(
    EndpointAuthHelper& helper, Transaction& transaction, int64_t conversationId) {
    Json::JsonArray messages;
    for (const KeyValueTable& row : TableHelpers::AssistantMessages(helper.GetDatabaseHelper())
                                        .GetMessages(transaction, conversationId)) {
        const std::string& text = Column(row, DbSchema::kAssistantMessagesDisplayText);
        if (text.empty()) continue;  // a notice, or only tools' results
        messages.push_back(Json::Value(Json::JsonObject{
            {"role", Column(row, DbSchema::kAssistantMessagesRole)},
            {"text", text},
            {"created_us", Number(row, DbSchema::kAssistantMessagesCreatedUs)},
            {"feedback", TextOrNull(row, DbSchema::kAssistantMessagesFeedback)},
            {"note", TextOrNull(row, DbSchema::kAssistantMessagesFeedbackNote)},
        }));
    }
    return Json::Value(std::move(messages));
}

// ---- Routing ----

void Handle(WebApp* webApp, const crow::request& req, crow::response& resp,
    const std::function<void(EndpointAuthHelper&)>& answer) {
    try {
        EndpointAuthHelper helper(*webApp, req, resp);
        helper.Initialize();
        answer(helper);
    } catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    } catch (...) {
        resp = ErrorResponse::InternalError("assistant reports: unknown exception");
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/usage")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp,
                    [&](EndpointAuthHelper& helper) { GetAssistantUsage(helper, resp); });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/extra_charge_limit")
            .methods(crow::HTTPMethod::Put)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    PutAssistantExtraChargeLimit(helper, req, resp);
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/flagged")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp,
                    [&](EndpointAuthHelper& helper) { GetAssistantFlagged(helper, req, resp); });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/flagged/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        GetAssistantFlaggedConversation(helper, resp, id);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/troubled")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp,
                    [&](EndpointAuthHelper& helper) { GetAssistantTroubled(helper, req, resp); });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/troubled/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        GetAssistantTroubledConversation(helper, resp, id);
                    });
                });
    }
} g_setupRouting;

}  // namespace

void GetAssistantUsage(EndpointAuthHelper& helper, crow::response& resp) {
    ForAdmin(helper, resp, [&](Transaction& transaction, const AssistantSettings& settings) {
        const std::string timeZone = StudioTimeZone(helper, transaction);
        const int64_t today = DateTimeUtil::LocalDateTokenUs(
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()")), timeZone);
        const int64_t thisMonth = DateTimeUtil::StartOfContainingMonthUs(today);
        std::vector<int64_t> months{thisMonth};
        for (int i = 0; i < kMonthsBefore; ++i) {
            // The microsecond before a month's 1st is in the month before.
            months.push_back(DateTimeUtil::StartOfContainingMonthUs(months.back() - 1));
        }

        std::map<int64_t, TierTotals> usage;
        for (const KeyValueTable& row :
             TableHelpers::AssistantReads().GetUsageSince(transaction, months.back())) {
            usage[Number(row, DbSchema::kAssistantUsageMonthlyMonthDateUs)]
                 [Column(row, DbSchema::kAssistantUsageMonthlyTier)] =
                Totals{Number(row, DbSchema::kAssistantUsageMonthlyMessages),
                    Number(row, DbSchema::kAssistantUsageMonthlyConversations),
                    Number(row, DbSchema::kAssistantUsageMonthlyRefusals),
                    Number(row, DbSchema::kAssistantUsageMonthlyCostMicros)};
        }
        Json::JsonArray monthsJson;
        const ExtraUsage extra = ExtraUsage::Load(transaction, *helper.GetSecretsHelper());
        for (int64_t month : months) {
            monthsJson.push_back(MonthJson(month, usage[month], extra.Get(month)));
        }

        const TableHelpers::AssistantUsageMonthly::StudioMonth studio =
            TableHelpers::AssistantUsageMonthly(helper.GetDatabaseHelper())
                .GetStudioMonth(transaction, thisMonth);
        const bool hasAllowance = settings.allowance.includedMessages > 0;
        const int64_t budget = settings.monthlyBudgetCents;
        resp = JsonAnswer({
            {"month_date_us", thisMonth},
            {"resets_us", DateTimeUtil::CalendarDateWallClockToUs(
                DateTimeUtil::EndOfContainingMonthUs(today), 0, timeZone)},
            {"budget", hasAllowance ? Json::Value(nullptr) : Json::Value(Json::JsonObject{
                {"cents", budget},
                {"spent_micros", studio.costMicros},
                // For the budget as it is now: raising it starts them over.
                {"alerted_80", studio.budgetAlert80Cents > 0 && studio.budgetAlert80Cents >= budget},
                {"alerted_100", studio.budgetAlert100Cents > 0 && studio.budgetAlert100Cents >= budget},
            })},
            {"groups", GroupsJson(transaction, settings, thisMonth, usage[thisMonth])},
            {"months", Json::Value(std::move(monthsJson))},
            {"tools", ToolsJson(TableHelpers::AssistantToolUsageMonthly(helper.GetDatabaseHelper())
                                    .GetMonth(transaction, thisMonth))},
            {"allowance", hasAllowance
                ? AllowanceJson(settings.allowance, extra.Get(thisMonth), studio)
                : Json::Value(nullptr)},
        });
    });
}

void PutAssistantExtraChargeLimit(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    std::vector<::Mail::MailMessage> mails;
    ForAdmin(helper, resp, [&](Transaction& transaction, const AssistantSettings& settings) {
        const Json::Value* cents = nullptr;
        const Json::Value body =
            Claude::IsJson(req.body) ? Json::Value::FromText(req.body) : Json::Value(nullptr);
        if (!body.HasChildren() || !body.HasChild("cents", &cents) || !cents->Is<int64_t>()) {
            resp = ErrorResponse::ValidationError("Say how many cents.", "cents");
            return;
        }
        const int64_t toCents = cents->Get<int64_t>();
        const std::string timeZone = StudioTimeZone(helper, transaction);
        AssistantLimits limits(
            helper.GetDatabaseHelper(), settings, timeZone, helper.GetSecretsHelper());
        const ExtraChargeLimitChange change = limits.ChangeExtraChargeLimit(transaction, toCents,
            {helper.GetSession().GetPersonId(), Auth::ResolveClientIp(req),
                req.get_header_value("User-Agent")});
        using Outcome = ExtraChargeLimitChange::Outcome;
        if (change.outcome == Outcome::NotALimit) {
            resp = ErrorResponse::ValidationError(change.problem, "cents");
            return;
        }
        if (change.Refused()) {
            resp = ErrorResponse::Create("conflict", "Conflict", 409, change.problem,
                {{"code", change.outcome == Outcome::BelowUsed ? "assistant_limit_below_used"
                                                                : "assistant_no_allowance"}});
            return;
        }
        if (change.outcome == Outcome::Changed) {
            mails = LimitMails(helper, transaction, timeZone, change.fromCents, toCents);
        }
        resp = JsonAnswer({{"cents", toCents}});
    });
    // Once it's committed: nobody hears of a change that wasn't kept.
    if (!mails.empty()) {
        ThreadPool::GetInstance().Queue(
            [mail = helper.GetMailHelper(), mails] { SendExtraChargeLimitMails(mail, mails); });
    }
}

void GetAssistantFlagged(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForFlagged(helper, resp, [&](Transaction& transaction) {
        const std::optional<int64_t> before = ReadBefore(req, resp);
        if (!before) return;
        resp = PageAnswer(
            TableHelpers::AssistantReads().GetFlagged(transaction, *before, kConversationsPerPage + 1),
            FlaggedJson);
    });
}

void GetAssistantFlaggedConversation(
    EndpointAuthHelper& helper, crow::response& resp, int64_t conversationId) {
    ForFlagged(helper, resp, [&](Transaction& transaction) {
        const KeyValueTable conversation =
            TableHelpers::AssistantReads().GetFlaggedConversation(transaction, conversationId);
        if (conversation.empty()) {
            resp = ErrorResponse::NotFound("There is no such flagged conversation.");
            return;
        }
        Json::JsonObject json = FlaggedJson(conversation);
        json["messages"] = MessagesJson(helper, transaction, conversationId);
        resp = JsonAnswer(std::move(json));
    });
}

void GetAssistantTroubled(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForAdmin(helper, resp, [&](Transaction& transaction, const AssistantSettings& settings) {
        const std::optional<int64_t> before = ReadBefore(req, resp);
        if (!before) return;
        const KeyValueTableArray rows = TableHelpers::AssistantReads().GetTroubled(transaction,
            helper.GetSession().GetPersonId(), settings.shareFlagged, *before, kConversationsPerPage + 1);
        const ToolsByConversation tools = ToolsOf(transaction, rows);
        resp = PageAnswer(rows, [&](const KeyValueTable& row) { return TroubledJson(row, tools); });
    });
}

void GetAssistantTroubledConversation(
    EndpointAuthHelper& helper, crow::response& resp, int64_t conversationId) {
    ForAdmin(helper, resp, [&](Transaction& transaction, const AssistantSettings& settings) {
        const KeyValueTable conversation = TableHelpers::AssistantReads().GetReadableConversation(
            transaction, helper.GetSession().GetPersonId(), settings.shareFlagged, conversationId);
        if (conversation.empty()) {
            resp = ErrorResponse::NotFound("There is no such conversation.");
            return;
        }
        Json::JsonObject json = TroubledJson(conversation, ToolsOf(transaction, {conversation}));
        json["messages"] = MessagesJson(helper, transaction, conversationId);
        resp = JsonAnswer(std::move(json));
    });
}

}  // namespace Endpoints
