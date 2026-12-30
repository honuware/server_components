#include "endpoints/assistant_reports.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/assistant_allowance.h"
#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_person_usage_daily.h"
#include "sql_util/table_helpers/assistant_tool_usage_monthly.h"
#include "sql_util/table_helpers/assistant_usage_monthly.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/date_time_util.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

struct Reply {
    int code = 0;
    std::string body;
    Json::Value json;
};

// A site with an admin signed in, and no assistant switched on.
struct Site {
    Site(Transaction& transaction, TestDatabaseUtil& testDb)
        : txn(transaction), database(testDb.GetDatabaseHelper()), helper(transaction, testDb) {
        // Its time zone is Los Angeles.
        helper.GetWebApp().SetService<Assistant::AssistantContextProvider>(
            std::make_shared<Assistant::Test::SiteContext>());
        const int64_t today = DateTimeUtil::LocalDateTokenUs(
            std::stoll(txn.RunSqlStatementReturningOneValue("SELECT now_us()")), "America/Los_Angeles");
        month = DateTimeUtil::StartOfContainingMonthUs(today);
        person = helper.SignInAsNewPerson(txn, "admin@example.com");
        TableHelpers::RoleAssignments(database).AddRoleAssignment(txn, person,
            std::stoll(TableHelpers::Roles(database).GetRole(txn, DbSchema::kRoleNameAdmin).at("id")));
    }

    void Set(std::string_view key, std::string_view value) {
        helper.GetSecretsHelper()->AddSecret(txn, std::string(key), std::string(value));
    }
    Reply Get(const std::string& path, const std::string& query = "") {
        crow::request request;
        request.method = crow::HTTPMethod::Get;
        request.url = "/api/assistant/" + path;
        if (!query.empty()) request.url_params = crow::query_string(query);
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        return {response.code, response.body, Json::Value::FromText(response.body)};
    }
    Reply PutLimit(const std::string& body) {
        crow::request request;
        request.method = crow::HTTPMethod::Put;
        request.url = "/api/assistant/extra_charge_limit";
        request.body = body;
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        ThreadPool::Shutdown();  // the emails
        return {response.code, response.body, Json::Value::FromText(response.body)};
    }
    // Someone asks, a tool answers, and the reply gets a thumb ("" for none).
    int64_t Converse(const std::string& words, std::string_view thumb) {
        TableHelpers::AssistantConversations conversations(database);
        TableHelpers::AssistantMessages messages(database);
        const int64_t id = conversations.AddConversation(txn, person, "member", "t", "s");
        messages.AddMessage(txn, {.conversationId = id, .position = 0, .role = "user",
            .contentJson = "[]", .displayText = words});
        messages.AddMessage(txn, {.conversationId = id, .position = 1, .role = "system",
            .contentJson = R"([{"type":"text","text":"a notice"}])"});
        messages.AddMessage(txn, {.conversationId = id, .position = 2, .role = "user",
            .contentJson = R"([{"type":"tool_result","content":"a tool result"}])"});
        const int64_t reply = messages.AddMessage(txn, {.conversationId = id, .position = 3,
            .role = "assistant", .contentJson = "[]", .displayText = "I can't say."});
        messages.SetFeedback(txn, reply, thumb, thumb.empty() ? "" : "Not much help");
        return id;
    }

    Transaction& txn;
    DatabaseHelper database;
    EndpointTestHelper helper;
    int64_t month = 0;
    int64_t person = 0;
};

void WithSite(const char* name, const std::function<void(Site&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Site site(transaction, testDb);
        test(site);
    });
}

const Json::Value& Of(const Json::Value& list, const char* key, const std::string& value) {
    for (const Json::Value& one : list.GetArray()) {
        if (one[key].Get<std::string>() == value) return one;
    }
    throw std::runtime_error("no " + value);
}

TEST(AssistantReportsTest, OnlyAnAdminMayLook) {
    WithSite("AssistantReportsWho", [](Site& site) {
        const std::string flagged = "flagged/" + std::to_string(site.Converse("Hi", "down"));
        for (const std::string& path : {std::string("usage"), std::string("flagged"), flagged}) {
            EXPECT_EQ(site.Get(path).code, 200) << path;
        }
        const int64_t staff = site.helper.SignInAsNewPerson(site.txn, "staff@example.com");
        site.helper.GrantPermissionToPerson(site.txn, staff, "staff_access");
        for (const std::string& path : {std::string("usage"), std::string("flagged"), flagged}) {
            EXPECT_EQ(site.Get(path).code, 403) << path;
        }
        site.helper.GetCookieManagerTest()->ClearCookies();
        for (const std::string& path : {std::string("usage"), std::string("flagged"), flagged}) {
            EXPECT_EQ(site.Get(path).code, 401) << path;
        }
    });
}

TEST(AssistantReportsTest, UsageIsThisMonthAndTheTwelveBeforeByTier) {
    WithSite("AssistantReportsMonths", [](Site& site) {
        TableHelpers::AssistantUsageMonthly usage(site.database);
        const auto monthsAgo = [&](int months) {
            int64_t month = site.month;
            while (months-- > 0) month = DateTimeUtil::StartOfContainingMonthUs(month - 1);
            return month;
        };
        const auto add = [&](int64_t month, std::string_view tier, int64_t messages) {
            TableHelpers::AssistantUsage more;
            more.messages = messages;
            more.conversations = 1;
            more.refusals = 2;
            more.costMicros = messages * 1000;
            usage.Add(site.txn, month, tier, more);
        };
        add(site.month, "member", 10);
        add(site.month, "admin", 5);
        add(monthsAgo(12), "staff", 7);
        add(monthsAgo(13), "staff", 99);

        const Reply reply = site.Get("usage");
        ASSERT_EQ(reply.code, 200) << reply.body;
        EXPECT_EQ(reply.json["month_date_us"].Get<int64_t>(), site.month);
        EXPECT_GT(reply.json["resets_us"].Get<int64_t>(), site.month);
        const Json::JsonArray& months = reply.json["months"].GetArray();
        ASSERT_EQ(months.size(), 13u);
        EXPECT_EQ(months[0]["month_date_us"].Get<int64_t>(), site.month);
        EXPECT_EQ(months[0]["messages"].Get<int64_t>(), 15);
        EXPECT_EQ(months[0]["conversations"].Get<int64_t>(), 2);
        EXPECT_EQ(months[0]["refusals"].Get<int64_t>(), 4);
        EXPECT_EQ(months[0]["cost_micros"].Get<int64_t>(), 15'000);
        EXPECT_EQ(Of(months[0]["tiers"], "tier", "member")["messages"].Get<int64_t>(), 10);
        EXPECT_EQ(Of(months[0]["tiers"], "tier", "visitor")["messages"].Get<int64_t>(), 0);
        EXPECT_EQ(months[1]["messages"].Get<int64_t>(), 0) << "a quiet month is there too";
        EXPECT_EQ(months[12]["month_date_us"].Get<int64_t>(), monthsAgo(12));
        EXPECT_EQ(months[12]["messages"].Get<int64_t>(), 7);
        EXPECT_TRUE(reply.json["allowance"].IsNull());
    });
}

TEST(AssistantReportsTest, EachGroupIsShownAgainstItsLimits) {
    WithSite("AssistantReportsGroups", [](Site& site) {
        site.Set(Secrets::kAssistantEnabledForMembers, "true");
        site.Set(Secrets::kAssistantMonthlyMessagesMember, "2");
        site.Set(Secrets::kAssistantGroupMonthlyMessagesMember, "500");
        site.Set(Secrets::kAssistantMonthlyMessagesStaff, "");
        site.Set(Secrets::kAssistantGroupMonthlyMessagesStaff, "");
        TableHelpers::AssistantPersonUsageDaily daily(site.database);
        daily.AddMessage(site.txn, site.person, site.month, "member");
        daily.AddMessage(site.txn, site.person, site.month, "member");
        TableHelpers::AssistantUsage two;
        two.messages = 2;
        TableHelpers::AssistantUsageMonthly(site.database).Add(site.txn, site.month, "member", two);

        const Reply reply = site.Get("usage");
        ASSERT_EQ(reply.json["groups"].GetArray().size(), 4u) << reply.body;
        const Json::Value& members = Of(reply.json["groups"], "tier", "member");
        EXPECT_TRUE(members["enabled"].Get<bool>());
        EXPECT_EQ(members["messages"].Get<int64_t>(), 2);
        EXPECT_EQ(members["group_monthly_messages"].Get<int64_t>(), 500);
        EXPECT_EQ(members["monthly_messages"].Get<int64_t>(), 2);
        EXPECT_EQ(members["people_at_monthly_limit"].Get<int64_t>(), 1);
        const Json::Value& staff = Of(reply.json["groups"], "tier", "staff");
        EXPECT_FALSE(staff["enabled"].Get<bool>());
        EXPECT_TRUE(staff["group_monthly_messages"].IsNull());
        EXPECT_TRUE(staff["monthly_messages"].IsNull());
        EXPECT_TRUE(staff["people_at_monthly_limit"].IsNull());
    });
}

TEST(AssistantReportsTest, TheBudgetItsAlertsAndTheToolsAreShown) {
    WithSite("AssistantReportsBudget", [](Site& site) {
        site.Set(Secrets::kAssistantMonthlyBudgetCents, "1000");
        TableHelpers::AssistantUsageMonthly usage(site.database);
        TableHelpers::AssistantUsage spent;
        spent.costMicros = 8'500'000;
        usage.Add(site.txn, site.month, "admin", spent);
        usage.SetAlertSent(site.txn, site.month, "admin",
            DbSchema::kAssistantUsageMonthlyBudgetAlert80Cents, 1000);
        TableHelpers::AssistantToolUsageMonthly tools(site.database);
        tools.AddCall(site.txn, site.month, "class_list", true);
        tools.AddCall(site.txn, site.month, "page_open", false);
        tools.AddCall(site.txn, site.month, "page_open", false);

        const Reply reply = site.Get("usage");
        const Json::Value& budget = reply.json["budget"];
        EXPECT_EQ(budget["cents"].Get<int64_t>(), 1000) << reply.body;
        EXPECT_EQ(budget["spent_micros"].Get<int64_t>(), 8'500'000);
        EXPECT_TRUE(budget["alerted_80"].Get<bool>());
        EXPECT_FALSE(budget["alerted_100"].Get<bool>());
        ASSERT_EQ(reply.json["tools"].GetArray().size(), 2u);
        EXPECT_EQ(reply.json["tools"][0]["name"].Get<std::string>(), "page_open");
        EXPECT_EQ(reply.json["tools"][0]["calls"].Get<int64_t>(), 2);
        EXPECT_EQ(reply.json["tools"][1]["refusals"].Get<int64_t>(), 1);

        site.Set(Secrets::kAssistantMonthlyBudgetCents, "2000");
        EXPECT_FALSE(site.Get("usage").json["budget"]["alerted_80"].Get<bool>()) << "a new budget";
    });
}

TEST(AssistantReportsTest, AStudioWithAnAllowanceSeesItAndNotTheBudget) {
    WithSite("AssistantReportsAllowance", [](Site& site) {
        site.Set(Secrets::kAssistantIncludedMessages, "10");
        site.Set(Secrets::kAssistantExtraChargeLimitCents, "2000");
        TableHelpers::AssistantUsage sent;
        sent.messages = 13;
        TableHelpers::AssistantUsageMonthly(site.database).Add(site.txn, site.month, "member", sent);
        const int64_t lastMonth = DateTimeUtil::StartOfContainingMonthUs(site.month - 1);
        Assistant::ExtraUsage extra;
        Assistant::ExtraMonth month;
        month.messages = 3;
        month.chargeMillicents = 1200;
        extra.Set(site.month, month);
        month.messages = 500;
        month.chargeMillicents = 200'000;
        extra.Set(lastMonth, month);
        extra.Save(site.txn, *site.helper.GetSecretsHelper());

        const Reply reply = site.Get("usage");
        ASSERT_EQ(reply.code, 200) << reply.body;
        EXPECT_TRUE(reply.json["budget"].IsNull());
        const Json::Value& allowance = reply.json["allowance"];
        const auto number = [&](const char* name) { return allowance[name].Get<int64_t>(); };
        EXPECT_EQ(number("included_messages"), 10);
        EXPECT_EQ(number("messages"), 13);
        EXPECT_EQ(number("included_used"), 10);
        EXPECT_EQ(number("included_left"), 0);
        EXPECT_EQ(number("extra_messages"), 3);
        EXPECT_EQ(number("extra_left"), 4997);
        EXPECT_EQ(number("extra_charge_micros"), 12'000);
        EXPECT_EQ(number("extra_charge_cents"), 1) << "1.2, rounded down";
        EXPECT_EQ(number("extra_price_cents_per_thousand"), 400);
        EXPECT_EQ(number("extra_charge_limit_cents"), 2000);
        EXPECT_EQ(number("extra_messages_at_limit"), 5000);
        EXPECT_FALSE(allowance["resting"].Get<bool>());

        // What each month's bill needs.
        const Json::Value& months = reply.json["months"];
        EXPECT_EQ(months[0]["extra_messages"].Get<int64_t>(), 3);
        EXPECT_EQ(months[1]["extra_messages"].Get<int64_t>(), 500);
        EXPECT_EQ(months[1]["extra_charge_cents"].Get<int64_t>(), 200);
        EXPECT_EQ(months[1]["extra_charge_micros"].Get<int64_t>(), 2'000'000);
        EXPECT_EQ(months[2]["extra_messages"].Get<int64_t>(), 0);

        site.Set(Secrets::kAssistantExtraChargeLimitCents, "1");
        EXPECT_TRUE(site.Get("usage").json["allowance"]["resting"].Get<bool>());
    });
}

TEST(AssistantReportsTest, ANewLimitForExtraMessagesIsSavedRecordedAndEmailedToEveryAdmin) {
    WithSite("AssistantReportsLimit", [](Site& site) {
        site.Set(Secrets::kMailSenderName, "Studio One");
        site.Set(Secrets::kMailSenderAddress, "studio@example.com");
        site.Set(Secrets::kAssistantIncludedMessages, "10");
        // Another admin, and a member of staff, who hears nothing.
        const auto session = site.helper.GetCookieManagerTest()->GetCookies().at("session_token");
        const int64_t other = site.helper.SignInAsNewPerson(site.txn, "other@example.com");
        TableHelpers::RoleAssignments(site.database).AddRoleAssignment(site.txn, other,
            std::stoll(TableHelpers::Roles(site.database)
                           .GetRole(site.txn, DbSchema::kRoleNameAdmin).at("id")));
        const int64_t staff = site.helper.SignInAsNewPerson(site.txn, "staff@example.com");
        site.helper.GrantPermissionToPerson(site.txn, staff, "staff_access");
        EXPECT_EQ(site.PutLimit(R"({"cents":2000})").code, 403);
        site.helper.GetCookieManagerTest()->SetCookie("session_token", session, {});

        const Reply saved = site.PutLimit(R"({"cents":2000})");
        ASSERT_EQ(saved.code, 200) << saved.body;
        EXPECT_EQ(saved.json["cents"].Get<int64_t>(), 2000);
        EXPECT_EQ(site.Get("usage").json["allowance"]["extra_charge_limit_cents"].Get<int64_t>(), 2000);
        EXPECT_EQ(site.txn.RunSqlStatementReturningOneValue(
                      "SELECT person_id FROM auth_events "
                      "WHERE kind = 'assistant_extra_charge_limit_changed'"),
            std::to_string(site.person));

        std::vector<std::string> to;
        for (const auto& mail : site.helper.GetMailHelper()->GetMessages()) {
            to.push_back(mail.GetTo().front().address);
            EXPECT_THAT(mail.GetBodyText(), HasSubstr("From: 0.00 USD\r\nTo: 20.00 USD\r\n"));
            EXPECT_THAT(mail.GetBodyText(), HasSubstr("Signed In changed"));
        }
        EXPECT_THAT(to, ::testing::IsSupersetOf({"admin@example.com", "other@example.com"}));
        EXPECT_THAT(to, Not(::testing::Contains("staff@example.com")));

        const size_t mails = to.size();
        EXPECT_EQ(site.PutLimit(R"({"cents":2000})").code, 200);
        EXPECT_EQ(site.helper.GetMailHelper()->GetMessages().size(), mails) << "nothing changed";
    });
}

TEST(AssistantReportsTest, PlatformSupportIsntEmailedAboutANewLimit) {
    WithSite("AssistantReportsLimitSupport", [](Site& site) {
        site.Set(Secrets::kMailSenderName, "Studio One");
        site.Set(Secrets::kMailSenderAddress, "studio@example.com");
        site.Set(Secrets::kAssistantIncludedMessages, "10");
        // As a visit leaves them: with the administrator role.
        const int64_t support = TableHelpers::People(site.database).EnsureSupportPerson(site.txn);
        TableHelpers::RoleAssignments(site.database).AddRoleAssignment(site.txn, support,
            std::stoll(TableHelpers::Roles(site.database)
                           .GetRole(site.txn, DbSchema::kRoleNameAdmin).at("id")));

        ASSERT_EQ(site.PutLimit(R"({"cents":2000})").code, 200);
        std::vector<std::string> to;
        for (const auto& mail : site.helper.GetMailHelper()->GetMessages()) {
            to.push_back(mail.GetTo().front().address);
        }
        EXPECT_THAT(to, ::testing::Contains("admin@example.com"));
        EXPECT_THAT(to, Not(::testing::Contains(std::string(TableHelpers::kSupportPersonEmail))));
    });
}

TEST(AssistantReportsTest, ALimitThatCantBeSetSaysWhyAndChangesNothing) {
    WithSite("AssistantReportsBadLimit", [](Site& site) {
        const Reply none = site.PutLimit(R"({"cents":2000})");
        EXPECT_EQ(none.code, 409);
        EXPECT_THAT(none.body, HasSubstr("assistant_no_allowance"));

        site.Set(Secrets::kAssistantIncludedMessages, "10");
        site.Set(Secrets::kAssistantExtraChargeLimitCents, "2000");
        Assistant::ExtraUsage extra;
        Assistant::ExtraMonth month;
        month.messages = 3000;
        month.chargeMillicents = 1'200'000;
        extra.Set(site.month, month);
        extra.Save(site.txn, *site.helper.GetSecretsHelper());
        const Reply below = site.PutLimit(R"({"cents":1199})");
        EXPECT_EQ(below.code, 409);
        EXPECT_THAT(below.body, HasSubstr("assistant_limit_below_used"));
        EXPECT_THAT(below.body, HasSubstr("You've used 12.00 USD of extra messages this month"));

        for (const char* body : {"", "{", "[]", "{}", R"({"cents":"2000"})", R"({"cents":12.5})",
                 R"({"cents":-1})", R"({"cents":100001})"}) {
            EXPECT_EQ(site.PutLimit(body).code, 400) << body;
        }
        EXPECT_EQ(site.helper.GetSecretsHelper()->LookupSecretTest(
                      Secrets::kAssistantExtraChargeLimitCents), "2000");
        EXPECT_TRUE(site.helper.GetMailHelper()->GetMessages().empty());

        site.helper.GetCookieManagerTest()->ClearCookies();
        EXPECT_EQ(site.PutLimit(R"({"cents":2000})").code, 401);
    });
}

TEST(AssistantReportsTest, OnlyFlaggedConversationsAreShown) {
    WithSite("AssistantReportsFlagged", [](Site& site) {
        const int64_t flagged = site.Converse("Where is my refund?", "down");
        const int64_t liked = site.Converse("A liked secret", "up");
        const int64_t plain = site.Converse("A plain secret", "");

        const Reply list = site.Get("flagged");
        ASSERT_EQ(list.code, 200) << list.body;
        ASSERT_EQ(list.json["conversations"].GetArray().size(), 1u);
        EXPECT_EQ(list.json["conversations"][0]["id"].Get<int64_t>(), flagged);
        EXPECT_EQ(list.json["conversations"][0]["flags"].Get<int64_t>(), 1);
        EXPECT_FALSE(list.json["more"].Get<bool>());
        EXPECT_THAT(list.body, Not(HasSubstr("refund"))) << "the list has no text";

        const Reply one = site.Get("flagged/" + std::to_string(flagged));
        ASSERT_EQ(one.code, 200) << one.body;
        ASSERT_EQ(one.json["messages"].GetArray().size(), 2u);
        EXPECT_EQ(one.json["messages"][0]["text"].Get<std::string>(), "Where is my refund?");
        EXPECT_TRUE(one.json["messages"][0]["feedback"].IsNull());
        EXPECT_EQ(one.json["messages"][1]["feedback"].Get<std::string>(), "down");
        EXPECT_EQ(one.json["messages"][1]["note"].Get<std::string>(), "Not much help");
        for (const char* hidden : {"a notice", "a tool result", "admin@example.com", "Signed"}) {
            EXPECT_THAT(one.body, Not(HasSubstr(hidden)));
        }

        for (int64_t other : {liked, plain, plain + 1000}) {
            const Reply reply = site.Get("flagged/" + std::to_string(other));
            EXPECT_EQ(reply.code, 404);
            EXPECT_THAT(reply.body, Not(HasSubstr("secret")));
        }
        // A thumb taken back takes the conversation with it.
        site.txn.RunSqlStatement("UPDATE assistant_messages SET feedback = NULL");
        EXPECT_EQ(site.Get("flagged/" + std::to_string(flagged)).code, 404);
        EXPECT_TRUE(site.Get("flagged").json["conversations"].GetArray().empty());
    });
}

TEST(AssistantReportsTest, WithSharingOffNoConversationIsShown) {
    WithSite("AssistantReportsSharing", [](Site& site) {
        const int64_t flagged = site.Converse("Where is my refund?", "down");
        site.Set(Secrets::kAssistantShareFlagged, "false");
        for (const std::string& path : {std::string("flagged"), "flagged/" + std::to_string(flagged)}) {
            const Reply reply = site.Get(path);
            EXPECT_EQ(reply.code, 403) << path;
            EXPECT_EQ(reply.json["code"].Get<std::string>(), "assistant_sharing_off");
            EXPECT_THAT(reply.body, Not(HasSubstr("refund")));
        }
        EXPECT_EQ(site.Get("usage").code, 200) << "which has no text";
    });
}

TEST(AssistantReportsTest, TheFlaggedListComesAPageAtATime) {
    WithSite("AssistantReportsPages", [](Site& site) {
        const int64_t oldest = site.Converse("First", "down");
        for (int i = 0; i < 100; ++i) site.Converse("More", "down");
        const Reply first = site.Get("flagged");
        ASSERT_EQ(first.json["conversations"].GetArray().size(), 100u);
        EXPECT_TRUE(first.json["more"].Get<bool>());
        const int64_t last = first.json["conversations"][99]["id"].Get<int64_t>();
        const Reply second = site.Get("flagged", "?before=" + std::to_string(last));
        ASSERT_EQ(second.json["conversations"].GetArray().size(), 1u) << second.body;
        EXPECT_EQ(second.json["conversations"][0]["id"].Get<int64_t>(), oldest);
        EXPECT_FALSE(second.json["more"].Get<bool>());
        for (const char* bad : {"?before=x", "?before=0", "?before=-4"}) {
            EXPECT_EQ(site.Get("flagged", bad).code, 400) << bad;
        }
    });
}

// Someone's conversation, with a tool call, that went wrong in these ways.
int64_t Trouble(Site& site, int64_t asker, const std::string& tier,
    const std::vector<std::string>& troubles, std::string_view thumb = "") {
    TableHelpers::AssistantMessages messages(site.database);
    const int64_t id = TableHelpers::AssistantConversations(site.database)
        .AddConversation(site.txn, asker, tier, "t", "s");
    messages.AddMessage(site.txn, {.conversationId = id, .position = 0, .role = "user",
        .contentJson = R"([{"type":"text","text":"My secret refund"}])", .displayText = "My secret refund"});
    messages.AddMessage(site.txn, {.conversationId = id, .position = 1, .role = "assistant",
        .contentJson = R"([{"type":"text","text":"A secret look"},)"
                       R"({"type":"tool_use","id":"t1","name":"things_find","input":{"text":"secret"}},)"
                       R"({"type":"tool_use","id":"t2","name":"secret_refund_for_ann","input":{}},)"
                       R"({"type":"tool_use","id":"t3","name":"things_find","input":{"text":"a"}},)"
                       R"({"type":"tool_use","id":"t4","name":"cart_add","input":{"text":"a"}}])"});
    const int64_t reply = messages.AddMessage(site.txn, {.conversationId = id, .position = 2,
        .role = "assistant", .contentJson = "[]", .displayText = "A secret answer"});
    messages.SetFeedback(site.txn, reply, thumb, thumb.empty() ? "" : "A secret note");
    for (const std::string& trouble : troubles) {
        TableHelpers::AssistantConversationTroubles().AddTrouble(site.txn, id, trouble);
    }
    return id;
}

const Json::Value& WithId(const Json::Value& list, int64_t id) {
    for (const Json::Value& one : list.GetArray()) {
        if (one["id"].Get<int64_t>() == id) return one;
    }
    throw std::runtime_error("no " + std::to_string(id));
}

TEST(TroubledChatsEndpointTest, OnlyAnAdminMayLook) {
    WithSite("TroubledWho", [](Site& site) {
        const std::string mine =
            "troubled/" + std::to_string(Trouble(site, site.person, "admin", {"no_words"}));
        const auto codes = [&](int code) {
            EXPECT_EQ(site.Get("troubled").code, code);
            EXPECT_EQ(site.Get(mine).code, code);
        };
        codes(200);
        const int64_t staff = site.helper.SignInAsNewPerson(site.txn, "staff@example.com");
        site.helper.GrantPermissionToPerson(site.txn, staff, "staff_access");
        codes(403);
        site.helper.GetCookieManagerTest()->ClearCookies();
        codes(401);
    });
}

TEST(TroubledChatsEndpointTest, TheListSaysWhatWentWrongWithNobodysWordsOrName) {
    WithSite("TroubledList", [](Site& site) {
        TableHelpers::AssistantToolUsageMonthly(site.database)
            .AddCall(site.txn, site.month, "things_find", false);
        TableHelpers::AssistantToolUsageMonthly(site.database)
            .AddCall(site.txn, site.month, "cart_add", false);
        TableHelpers::People people(site.database);
        const int64_t member = people.AddPerson(site.txn, "marta@example.com", "Marta", "Quill", "h");
        const int64_t staff = people.AddPerson(site.txn, "stefan@example.com", "Stefan", "Quill", "h");
        const int64_t otherAdmin = people.AddPerson(site.txn, "adele@example.com", "Adele", "Quill", "h");
        const int64_t visitor = TableHelpers::AskerIdOfVisitor(
            TableHelpers::AssistantVisitors(site.database).Acknowledge(site.txn, "visitorkey", "addresskey", 1));
        Trouble(site, member, "member", {});  // went well
        const int64_t members = Trouble(site, member, "member", {"no_words", "asked_again"}, "down");
        const int64_t staffs = Trouble(site, staff, "staff", {"lost_tools"});
        const int64_t admins = Trouble(site, otherAdmin, "admin", {"out_of_steps", "out_of_time"});
        const int64_t visitors = Trouble(site, visitor, "visitor", {"too_long"});
        const int64_t mine = Trouble(site, site.person, "admin", {"no_words"});
        const int64_t toolless = site.Converse("Another secret", "");
        TableHelpers::AssistantConversationTroubles().AddTrouble(site.txn, toolless, "no_words");

        const Reply list = site.Get("troubled");
        ASSERT_EQ(list.code, 200) << list.body;
        const Json::Value& chats = list.json["conversations"];
        std::vector<int64_t> ids;
        for (const Json::Value& chat : chats.GetArray()) ids.push_back(chat["id"].Get<int64_t>());
        EXPECT_EQ(ids, (std::vector<int64_t>{toolless, mine, visitors, admins, staffs, members})) << "newest first";
        EXPECT_FALSE(list.json["more"].Get<bool>());

        const auto expect = [&](int64_t id, const std::string& tier, const std::string& troubles, bool readable) {
            const Json::Value& chat = WithId(chats, id);
            EXPECT_EQ(chat["tier"].Get<std::string>(), tier);
            EXPECT_EQ(chat["troubles"].ToString(), troubles);
            EXPECT_EQ(chat["readable"].Get<bool>(), readable) << tier;
            EXPECT_EQ(chat["tools"].ToString(), R"(["things_find","cart_add"])")
                << "each once, and only ones the site has";
            EXPECT_GT(chat["created_us"].Get<int64_t>(), 0);
            EXPECT_GT(chat["last_message_us"].Get<int64_t>(), 0);
        };
        expect(members, "member", R"(["no_words","asked_again","thumbs_down"])", true);
        expect(staffs, "staff", R"(["lost_tools"])", false);
        expect(admins, "admin", R"(["out_of_steps","out_of_time"])", false);
        expect(visitors, "visitor", R"(["too_long"])", false);
        expect(mine, "admin", R"(["no_words"])", true);
        EXPECT_EQ(WithId(chats, toolless)["tools"].ToString(), "[]");

        for (const char* hidden : {"secret", "Marta", "Stefan", "Adele", "Quill", "example.com", "person",
                 "visitor_id", "visitorkey", "addresskey"}) {
            EXPECT_THAT(list.body, Not(HasSubstr(hidden)));
        }
    });
}

TEST(TroubledChatsEndpointTest, OnlyTheirOwnAndAFlaggedChatCanBeRead) {
    WithSite("TroubledRead", [](Site& site) {
        const int64_t member = TableHelpers::People(site.database)
            .AddPerson(site.txn, "marta@example.com", "Marta", "Quill", "h");
        const int64_t mine = Trouble(site, site.person, "admin", {"no_words"});
        const int64_t flagged = Trouble(site, member, "member", {"no_words"}, "down");
        const int64_t theirs = Trouble(site, member, "member", {"no_words"});
        const int64_t liked = Trouble(site, member, "member", {"no_words"}, "up");
        const auto get = [&](int64_t id) { return site.Get("troubled/" + std::to_string(id)); };

        for (int64_t id : {mine, flagged}) {
            const Reply one = get(id);
            ASSERT_EQ(one.code, 200) << one.body;
            EXPECT_EQ(one.json["id"].Get<int64_t>(), id);
            EXPECT_EQ(one.json["troubles"][0].Get<std::string>(), "no_words");
            ASSERT_EQ(one.json["messages"].GetArray().size(), 2u);
            EXPECT_EQ(one.json["messages"][0]["text"].Get<std::string>(), "My secret refund");
            EXPECT_EQ(one.json["messages"][1]["text"].Get<std::string>(), "A secret answer");
            EXPECT_THAT(one.body, Not(HasSubstr("Marta")));
        }
        const Reply missing = get(liked + 1000);
        EXPECT_EQ(missing.code, 404);
        for (int64_t id : {theirs, liked}) {
            const Reply refused = get(id);
            EXPECT_EQ(refused.code, 404);
            EXPECT_EQ(refused.body, missing.body) << "nothing says that it's there";
        }

        site.Set(Secrets::kAssistantShareFlagged, "false");
        EXPECT_EQ(get(mine).code, 200);
        EXPECT_EQ(get(flagged).code, 404);
        EXPECT_EQ(get(flagged).body, missing.body);
        const Reply list = site.Get("troubled");
        ASSERT_EQ(list.code, 200) << "which has no words";
        EXPECT_THAT(list.body, Not(HasSubstr("thumbs_down")));
        EXPECT_FALSE(WithId(list.json["conversations"], flagged)["readable"].Get<bool>());
        EXPECT_TRUE(WithId(list.json["conversations"], mine)["readable"].Get<bool>());
    });
}

TEST(TroubledChatsEndpointTest, TheListComesAPageAtATime) {
    WithSite("TroubledPages", [](Site& site) {
        const int64_t oldest = Trouble(site, site.person, "admin", {"no_words"});
        for (int i = 0; i < 100; ++i) Trouble(site, site.person, "admin", {"no_words"});
        const Reply first = site.Get("troubled");
        ASSERT_EQ(first.json["conversations"].GetArray().size(), 100u);
        EXPECT_TRUE(first.json["more"].Get<bool>());
        const int64_t last = first.json["conversations"][99]["id"].Get<int64_t>();
        const Reply second = site.Get("troubled", "?before=" + std::to_string(last));
        ASSERT_EQ(second.json["conversations"].GetArray().size(), 1u) << second.body;
        EXPECT_EQ(second.json["conversations"][0]["id"].Get<int64_t>(), oldest);
        EXPECT_FALSE(second.json["more"].Get<bool>());
        EXPECT_EQ(site.Get("troubled", "?before=x").code, 400);
    });
}

}  // namespace
}  // namespace Endpoints
