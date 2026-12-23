#include "endpoints/assistant_reports.h"

#include <algorithm>
#include <charconv>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "db_schema/assistant_tables.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_reads.h"
#include "sql_util/table_helpers/assistant_tool_usage_monthly.h"
#include "sql_util/table_helpers/assistant_usage_monthly.h"
#include "util/date_time_util.h"
#include "util/error_codes.h"
#include "util/error_response.h"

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

Json::Value MonthJson(int64_t monthDateUs, const TierTotals& month) {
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
    }
} g_setupRouting;

}  // namespace

void GetAssistantUsage(EndpointAuthHelper& helper, crow::response& resp) {
    ForAdmin(helper, resp, [&](Transaction& transaction, const AssistantSettings& settings) {
        // Its months are the studio's own, as the limits' are. Without an
        // assistant installed nothing was counted, and UTC does.
        const auto context = helper.GetService<AssistantContextProvider>();
        const std::string timeZone = context
            ? context->StudioTimeZone({transaction, helper.GetDatabaseHelper(), *helper.GetSecretsHelper()})
            : "";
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
        for (int64_t month : months) monthsJson.push_back(MonthJson(month, usage[month]));

        const TableHelpers::AssistantUsageMonthly::StudioMonth studio =
            TableHelpers::AssistantUsageMonthly(helper.GetDatabaseHelper())
                .GetStudioMonth(transaction, thisMonth);
        const int64_t budget = settings.monthlyBudgetCents;
        resp = JsonAnswer({
            {"month_date_us", thisMonth},
            {"resets_us", DateTimeUtil::CalendarDateWallClockToUs(
                DateTimeUtil::EndOfContainingMonthUs(today), 0, timeZone)},
            {"budget", Json::Value(Json::JsonObject{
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
            {"allowance", nullptr},
        });
    });
}

void GetAssistantFlagged(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForFlagged(helper, resp, [&](Transaction& transaction) {
        int64_t before = 0;
        if (const char* value = req.url_params.get("before")) {
            const std::string_view text(value);
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), before);
            if (error != std::errc() || end != text.data() + text.size() || before <= 0) {
                resp = ErrorResponse::ValidationError("It must be a conversation's id.", "before");
                return;
            }
        }
        const KeyValueTableArray rows =
            TableHelpers::AssistantReads().GetFlagged(transaction, before, kConversationsPerPage + 1);
        Json::JsonArray conversations;
        for (const KeyValueTable& row : rows) {
            if (static_cast<int64_t>(conversations.size()) == kConversationsPerPage) break;
            conversations.push_back(Json::Value(FlaggedJson(row)));
        }
        const bool more = rows.size() > conversations.size();
        resp = JsonAnswer({{"conversations", Json::Value(std::move(conversations))}, {"more", more}});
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
        Json::JsonObject json = FlaggedJson(conversation);
        json["messages"] = Json::Value(std::move(messages));
        resp = JsonAnswer(std::move(json));
    });
}

}  // namespace Endpoints
