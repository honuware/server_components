#include "endpoints/assistant.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <semaphore>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/engine/assistant_page_tools.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "db_schema/tenants.h"
#include "endpoints/assistant_service.h"
#include "test/src/util/database_test_helper.h"
#include "endpoints/endpoint_test_helper.h"
#include "db_schema/permissions.h"
#include "db_schema/roles.h"
#include "sql_util/table_helpers/roles.h"
#include "util/aws/aws_signature.h"
#include "util/claude/claude_stand_in.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

class SiteTools : public AssistantToolProvider {
public:
    std::vector<Assistant::AssistantTool> MakeTools(Transaction&, const LiveRequestPtr& live,
        const Assistant::AssistantPerson&) override {
        lastBody = live->Request().body;
        return Assistant::Test::MakeSiteTools(log);
    }
    std::shared_ptr<Assistant::Test::ToolLog> log = std::make_shared<Assistant::Test::ToolLog>();
    std::string lastBody;
};

struct Reply {
    int code = 0;
    std::string body;
    Json::Value json;

    std::string Code() const { return json["code"].Get<std::string>(); }
};

// A site with the assistant on for members, and a member signed in to it.
struct Site {
    Site(Transaction& transaction, TestDatabaseUtil& database, bool install = true)
        : txn(transaction), testDb(database), helper(transaction, database) {
        Set(Secrets::kAssistantEnabledForMembers, "true");
        if (install) Install(source);
        person = SignIn("member@example.com");
    }

    // As a server set to send messages to `where` starts.
    void Install(Claude::Source where) {
        source = where;
        Claude::ClaudeConfig config;
        config.source = where;
        config.workers = 1;
        config.queueSize = 1;
        InstallAssistant(helper.GetWebApp(), config, claude,
            {tools, std::make_shared<Assistant::AssistantCatalogs>(Assistant::Test::MakeCatalogs()),
                std::make_shared<Assistant::Test::SiteContext>(), toolLoading});
    }

    void Set(std::string_view key, std::string_view value) {
        helper.GetSecretsHelper()->AddSecret(txn, std::string(key), std::string(value));
    }
    int64_t SignIn(const std::string& email) { return helper.SignInAsNewPerson(txn, email); }

    Reply Send(crow::HTTPMethod method, const std::string& path, const std::string& body = "") {
        crow::request request;
        request.method = method;
        request.url = path;
        request.body = body;
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        // A turn answers from the assistant's thread.
        if (const auto pool = Pool()) pool->WaitUntilIdle();
        EXPECT_TRUE(response.is_completed()) << path;
        return {response.code, response.body, Json::Value::FromText(response.body)};
    }
    Reply Get(const std::string& path) { return Send(crow::HTTPMethod::Get, "/api/assistant/" + path); }
    Reply Post(const std::string& path, const std::string& body = "{}") {
        return Send(crow::HTTPMethod::Post, "/api/assistant/" + path, body);
    }

    std::shared_ptr<Assistant::AssistantWorkerPool> Pool() {
        return helper.GetWebApp().GetService<Assistant::AssistantWorkerPool>();
    }

    void GotIt() {
        EXPECT_EQ(Post("notice", R"({"version":)" + std::to_string(Assistant::NoticeVersion(source)) + "}").code, 200);
    }
    std::string Start() {
        return std::to_string(Post("conversations").json["conversation_id"].Get<int64_t>());
    }
    Reply Say(const std::string& conversation, const std::string& text) {
        return Post("conversations/" + conversation + "/messages", R"({"text":")" + text + R"("})");
    }
    std::string Count(const std::string& table) {
        return txn.RunSqlStatementReturningOneValue("SELECT COUNT(*) FROM " + table);
    }

    Transaction& txn;
    TestDatabaseUtil& testDb;
    std::shared_ptr<Claude::ScriptedClaude> claude = std::make_shared<Claude::ScriptedClaude>();
    std::shared_ptr<SiteTools> tools = std::make_shared<SiteTools>();
    Claude::Source source = Claude::Source::Bedrock;
    Assistant::ToolLoading toolLoading;
    EndpointTestHelper helper;
    int64_t person = 0;
};

void WithSite(const char* name, const std::function<void(Site&)>& test, bool install = true) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Site site(transaction, testDb, install);
        test(site);
    });
}

TEST(AssistantEndpointTest, SignedOutIsRefusedEverywhere) {
    WithSite("AssistantSignedOut", [](Site& site) {
        site.helper.GetCookieManagerTest()->ClearCookies();
        for (const char* path : {"status", "routes", "conversations/1"}) {
            EXPECT_EQ(site.Get(path).code, 401) << path;
        }
        for (const char* path : {"notice", "conversations", "conversations/1/messages",
                 "actions/1/confirm", "actions/1/cancel", "messages/1/feedback"}) {
            EXPECT_EQ(site.Post(path).code, 401) << path;
        }
    });
}

void ExpectUnavailable(Site& site) {
    const Reply status = site.Get("status");
    EXPECT_EQ(status.code, 200);
    EXPECT_EQ(status.body, R"({"available":false})");
    for (const char* path : {"routes", "conversations/1"}) {
        const Reply reply = site.Get(path);
        EXPECT_EQ(reply.code, 403) << path;
        EXPECT_EQ(reply.Code(), "assistant_unavailable") << path;
    }
    for (const char* path : {"notice", "conversations", "conversations/1/messages",
             "actions/1/confirm", "actions/1/cancel", "messages/1/feedback"}) {
        const Reply reply = site.Post(path);
        EXPECT_EQ(reply.code, 403) << path;
        EXPECT_EQ(reply.Code(), "assistant_unavailable") << path;
    }
}

TEST(AssistantEndpointTest, ASiteWithoutOneSaysSo) {
    WithSite("AssistantOff", [](Site& site) { ExpectUnavailable(site); }, /*install=*/false);
}

TEST(AssistantEndpointTest, EachGroupHasItsOwnSwitch) {
    WithSite("AssistantSwitches", [](Site& site) {
        const auto available = [&] { return site.Get("status").json["available"].Get<bool>(); };
        EXPECT_TRUE(available());
        site.Set(Secrets::kAssistantEnabledForMembers, "false");
        site.Set(Secrets::kAssistantEnabledForStaff, "true");
        site.Set(Secrets::kAssistantEnabledForAdmins, "true");
        ExpectUnavailable(site);

        site.helper.GrantPermissionToPerson(site.txn, site.person, "staff_access");
        EXPECT_TRUE(available());
        site.Set(Secrets::kAssistantEnabledForStaff, "false");
        ExpectUnavailable(site);

        const KeyValueTable admin = TableHelpers::Roles(site.testDb.GetDatabaseHelper())
            .GetRole(site.txn, DbSchema::kRoleNameAdmin);
        site.txn.RunSqlStatement(
            "INSERT INTO role_assignments (person_id, role_id) VALUES ($1, $2)",
            StringFromInt(site.person), admin.at("id"));
        EXPECT_TRUE(available());
        site.Set(Secrets::kAssistantEnabledForAdmins, "false");
        site.Set(Secrets::kAssistantEnabledForStaff, "true");
        site.Set(Secrets::kAssistantEnabledForMembers, "true");
        ExpectUnavailable(site);
    });
}

TEST(AssistantEndpointTest, NothingIsSentUntilTheNoticeIsRead) {
    WithSite("AssistantNotice", [](Site& site) {
        const Reply status = site.Get("status");
        const Json::Value& notice = status.json["notice"];
        EXPECT_TRUE(notice["needed"].Get<bool>());
        EXPECT_EQ(notice["version"].Get<int64_t>(), Assistant::NoticeVersion(site.source));
        EXPECT_THAT(notice["text"].Get<std::string>(), HasSubstr("Test Studio"));

        const std::string conversation = site.Start();
        const Reply early = site.Say(conversation, "Hi");
        EXPECT_EQ(early.code, 409);
        EXPECT_EQ(early.Code(), "assistant_notice_required");
        EXPECT_TRUE(site.claude->GetRequests().empty());
        EXPECT_EQ(site.Count("assistant_messages"), "0");

        EXPECT_EQ(site.Post("notice").code, 400) << "no version";
        const Reply old = site.Post("notice", R"({"version":0})");
        EXPECT_EQ(old.code, 409);
        EXPECT_EQ(old.Code(), "assistant_notice_changed");
        EXPECT_EQ(site.Say(conversation, "Hi").code, 409);

        site.GotIt();
        site.GotIt();  // twice is fine
        EXPECT_FALSE(site.Get("status").json["notice"]["needed"].Get<bool>());
        site.claude->QueueText("Hello.");
        EXPECT_EQ(site.Say(conversation, "Hi").code, 200);

        // A new version asks again.
        site.txn.RunSqlStatement("UPDATE assistant_notice_acknowledgements SET notice_version = 0");
        EXPECT_TRUE(site.Get("status").json["notice"]["needed"].Get<bool>());
        EXPECT_EQ(site.Say(conversation, "Hi").code, 409);
    });
}

TEST(AssistantEndpointTest, TheNoticeSaysWhereThisServerSendsMessagesAndAsksAgainWhenThatChanges) {
    WithSite("AssistantNoticeSource", [](Site& site) {
        const auto text = [&] { return site.Get("status").json["notice"]["text"].Get<std::string>(); };
        const auto needed = [&] { return site.Get("status").json["notice"]["needed"].Get<bool>(); };
        EXPECT_THAT(text(), HasSubstr("Amazon Bedrock"));
        const int bedrock = Assistant::NoticeVersion(site.source);
        site.GotIt();
        EXPECT_FALSE(needed());

        site.Install(Claude::Source::ClaudeApi);
        EXPECT_THAT(text(), HasSubstr("sent to Anthropic"));
        EXPECT_THAT(text(), Not(HasSubstr("Amazon")));
        EXPECT_TRUE(needed()) << "they agreed to something else";
        EXPECT_EQ(site.Say(site.Start(), "Hi").Code(), "assistant_notice_required");
        EXPECT_EQ(site.Post("notice", R"({"version":)" + std::to_string(bedrock) + "}").Code(),
            "assistant_notice_changed");
        site.GotIt();
        EXPECT_FALSE(needed());
    });
}

TEST(AssistantEndpointTest, AMessageIsAnsweredAndStaysForAReload) {
    WithSite("AssistantMessage", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        site.claude->QueueText("One mat.");
        const std::string body =
            R"({"text":"Any \"mats\"?","page":{"route":"booking","path":"/bookings/7","title":"Yoga"}})";
        const Reply reply = site.Post("conversations/" + conversation + "/messages", body);
        ASSERT_EQ(reply.code, 200) << reply.body;
        EXPECT_EQ(reply.json["text"].Get<std::string>(), "One mat.");
        EXPECT_EQ(reply.json["steps"][0].Get<std::string>(), "Looked up things");
        EXPECT_FALSE(reply.json["new_conversation"].Get<bool>());
        EXPECT_FALSE(reply.json["conversation_over"].Get<bool>());
        EXPECT_TRUE(reply.json["card"].IsNull());
        EXPECT_GT(reply.json["messages_left"].Get<int64_t>(), 0);
        EXPECT_EQ(site.tools->lastBody, body) << "a tool acts with the person's own request";
        EXPECT_THAT(site.claude->GetRequests()[0].messages[1].contentJson, HasSubstr("/bookings/7"));

        const Reply reloaded = site.Get("conversations/" + conversation);
        EXPECT_EQ(reloaded.code, 200);
        EXPECT_TRUE(reloaded.json["open"].Get<bool>());
        EXPECT_EQ(reloaded.json["messages"].Get<Json::JsonArray>().size(), 2u) << reloaded.body;
        EXPECT_EQ(reloaded.json["messages"][0]["text"].Get<std::string>(), "Any \"mats\"?");
        EXPECT_EQ(reloaded.json["messages"][1]["text"].Get<std::string>(), "One mat.");
        EXPECT_THAT(reloaded.body, Not(HasSubstr("at the studio"))) << "notices aren't shown";
    });
}

TEST(AssistantEndpointTest, TheAppsListAndSizeDecideWhichToolsAreDeferred) {
    const auto sentTools = [](Site& site) {
        site.GotIt();
        site.claude->QueueText("Hello.");
        EXPECT_EQ(site.Say(site.Start(), "Hi").code, 200);
        return site.claude->GetRequests().back().toolsJson;
    };
    std::string plain;
    WithSite("AssistantNothingDeferred", [&](Site& site) { plain = sentTools(site); });
    EXPECT_THAT(plain, Not(HasSubstr("defer_loading")));
    EXPECT_THAT(plain, Not(HasSubstr("tool_search")));

    WithSite("AssistantDeferred", [&](Site& site) {
        site.toolLoading.alwaysLoaded = {"things_find"};
        site.toolLoading.deferOver = 2;
        site.Install(site.source);
        const Json::Value sent = Json::Value::FromText(sentTools(site));
        ASSERT_GT(sent.GetArray().size(), 3u);
        EXPECT_EQ(sent.GetArray()[0]["type"], Json::Value("tool_search_tool_bm25_20251119"));
        int deferred = 0;
        for (const Json::Value& tool : sent.GetArray()) {
            const bool isDeferred = tool.GetChildren().count("defer_loading") > 0;
            deferred += isDeferred ? 1 : 0;
            const std::string name = tool["name"].Get<std::string>();
            if (name == "things_find" || name == "tool_search_tool_bm25") EXPECT_FALSE(isDeferred) << name;
            if (name == "cart_add" || name == "page_open") EXPECT_TRUE(isDeferred) << name;
        }
        EXPECT_EQ(deferred, static_cast<int>(sent.GetArray().size()) - 2);
    });

    // A size the member's tools don't pass: the request it always was.
    WithSite("AssistantBelowTheSize", [&](Site& site) {
        site.toolLoading.alwaysLoaded = {"things_find"};
        site.toolLoading.deferOver = 50;
        site.Install(site.source);
        EXPECT_EQ(sentTools(site), plain);
    });
}

TEST(AssistantEndpointTest, BadBodiesAreRefusedAndNotCounted) {
    WithSite("AssistantBadBodies", [](Site& site) {
        site.GotIt();
        const std::string messages = "conversations/" + site.Start() + "/messages";
        for (const std::string& body : {std::string("{}"), std::string("not json"), std::string("[]"),
                 std::string(R"({"text":"  "})"), std::string(R"({"text":7})"),
                 R"({"text":")" + std::string(2001, 'a') + R"("})",
                 R"({"text":"a","page":")" + std::string(70'000, 'a') + R"("})"}) {
            EXPECT_EQ(site.Post(messages, body).code, 400) << body.substr(0, 40);
        }
        EXPECT_EQ(site.Count("assistant_messages"), "0");
        // Characters, not bytes.
        std::string accents;
        for (int i = 0; i < 2000; ++i) accents += "\xC3\xA9";
        site.claude->QueueText("Oui.");
        EXPECT_EQ(site.Post(messages, R"({"text":")" + accents + R"("})").code, 200);
    });
}

TEST(AssistantEndpointTest, ACardIsShownConfirmedAndCancelled) {
    WithSite("AssistantCards", [](Site& site) {
        site.helper.GrantPermissionToPerson(site.txn, site.person, "change_things");
        site.GotIt();
        const std::string conversation = site.Start();
        const auto card = [&] {
            site.claude->QueueToolUse("t" + std::to_string(site.claude->GetRequests().size()),
                "thing_change", R"({"text":"a"})");
            const Reply reply = site.Say(conversation, "Change a");
            EXPECT_EQ(reply.json["card"]["card"]["title"].Get<std::string>(), "Change a") << reply.body;
            EXPECT_GT(reply.json["card"]["expires_us"].Get<int64_t>(), 0);
            return std::to_string(reply.json["card"]["action_id"].Get<int64_t>());
        };
        const std::string first = card();
        EXPECT_EQ(site.Get("conversations/" + conversation).json["card"]["action_id"].Get<int64_t>(),
            std::stoll(first)) << "a reloaded page shows it again";
        site.claude->QueueText("Changed.");
        const Reply done = site.Post("actions/" + first + "/confirm");
        ASSERT_EQ(done.code, 200) << done.body;
        EXPECT_EQ(done.json["text"].Get<std::string>(), "Changed.");
        EXPECT_EQ(done.json["answered_card"]["status"].Get<std::string>(), "done");
        const Reply twice = site.Post("actions/" + first + "/confirm");
        EXPECT_EQ(twice.code, 409);
        EXPECT_EQ(twice.Code(), "assistant_card_answered");
        EXPECT_TRUE(site.Get("conversations/" + conversation).json["card"].IsNull());

        const std::string second = card();
        site.claude->QueueText("Left as it is.");
        EXPECT_EQ(site.Post("actions/" + second + "/cancel").json["answered_card"]["status"]
                      .Get<std::string>(), "cancelled");

        const std::string third = card();
        site.txn.RunSqlStatement("UPDATE assistant_actions SET created_us = created_us - 660000000");
        EXPECT_TRUE(site.Get("conversations/" + conversation).json["card"].IsNull());
        const Reply late = site.Post("actions/" + third + "/confirm");
        EXPECT_EQ(late.code, 409);
        EXPECT_EQ(late.Code(), "assistant_card_expired");
        EXPECT_EQ(std::count(site.tools->log->calls.begin(), site.tools->log->calls.end(),
                      "thing_change a"), 1);
    });
}

TEST(AssistantEndpointTest, SomeoneElsesThingsArentThere) {
    WithSite("AssistantOthers", [](Site& site) {
        site.helper.GrantPermissionToPerson(site.txn, site.person, "change_things");
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueToolUse("t1", "thing_change", R"({"text":"a"})");
        const Reply asked = site.Say(conversation, "Change a");
        const std::string action = std::to_string(asked.json["card"]["action_id"].Get<int64_t>());
        const std::string message = std::to_string(asked.json["message_id"].Get<int64_t>());

        site.SignIn("other@example.com");
        site.GotIt();
        EXPECT_EQ(site.Get("conversations/" + conversation).code, 404);
        EXPECT_EQ(site.Say(conversation, "Hi").code, 404);
        EXPECT_EQ(site.Post("actions/" + action + "/confirm").code, 404);
        EXPECT_EQ(site.Post("actions/" + action + "/cancel").code, 404);
        EXPECT_EQ(site.Post("messages/" + message + "/feedback", R"({"feedback":"up"})").code, 404);
        EXPECT_EQ(site.Get("conversations/999999").code, 404);
        EXPECT_EQ(site.claude->GetRequests().size(), 1u);
    });
}

TEST(AssistantEndpointTest, FeedbackIsKeptOnAReply) {
    WithSite("AssistantFeedback", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        const int64_t id = site.Say(conversation, "Hi").json["message_id"].Get<int64_t>();
        const std::string path = "messages/" + std::to_string(id) + "/feedback";
        EXPECT_EQ(site.Post(path, R"({"feedback":"down","note":"Too short"})").code, 200);
        EXPECT_EQ(site.txn.RunSqlStatementReturningOneValue(
                      "SELECT feedback_note FROM assistant_messages WHERE feedback = 'down'"),
            "Too short");
        EXPECT_EQ(site.Get("conversations/" + conversation).json["messages"][1]["feedback"]
                      .Get<std::string>(), "down");
        EXPECT_EQ(site.Post(path, R"({"feedback":null})").code, 200);
        EXPECT_TRUE(site.Get("conversations/" + conversation).json["messages"][1]["feedback"].IsNull());
        EXPECT_EQ(site.Post(path, R"({"feedback":"great"})").code, 400);
        EXPECT_EQ(site.Post(path).code, 400);
        EXPECT_EQ(site.Post(path, R"({"feedback":"up","note":")" + std::string(1001, 'a') + R"("})").code, 400);
        const std::string own = site.txn.RunSqlStatementReturningOneValue(
            "SELECT id FROM assistant_messages WHERE role = 'user'");
        EXPECT_EQ(site.Post("messages/" + own + "/feedback", R"({"feedback":"up"})").code, 404)
            << "only on what the helpdesk said";
    });
}

TEST(AssistantEndpointTest, RoutesAreTheOnesThePersonMayUse) {
    WithSite("AssistantRoutes", [](Site& site) {
        const Reply member = site.Get("routes");
        EXPECT_EQ(member.code, 200);
        EXPECT_THAT(member.body, HasSubstr("\"booking\""));
        EXPECT_THAT(member.body, Not(HasSubstr("\"reports\"")));
        site.helper.GrantPermissionToPerson(site.txn, site.person, "view_reports");
        EXPECT_THAT(site.Get("routes").body, HasSubstr("\"reports\""));
    });
}

TEST(AssistantEndpointTest, EachLimitSaysWhichAndWhenItResets) {
    const auto limited = [](std::string_view key, const char* name) {
        WithSite("AssistantLimits", [&](Site& site) {
            site.GotIt();
            const std::string conversation = site.Start();
            site.Set(key, "1");
            site.claude->QueueText("Hello.");
            ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
            const Reply reply = site.Say(conversation, "Again");
            EXPECT_EQ(reply.code, 429) << name;
            EXPECT_EQ(reply.Code(), "assistant_limit");
            EXPECT_EQ(reply.json["limit"].Get<std::string>(), name);
            EXPECT_GT(reply.json["resets_us"].Get<int64_t>(), 0);
            const Reply status = site.Get("status");
            EXPECT_EQ(status.json["limit"]["limit"].Get<std::string>(), name);
            EXPECT_FALSE(status.json["limit"]["message"].Get<std::string>().empty());
            EXPECT_EQ(site.claude->GetRequests().size(), 1u);
        });
    };
    limited(Secrets::kAssistantDailyMessagesMember, "person_day");
    limited(Secrets::kAssistantMonthlyMessagesMember, "person_month");
    limited(Secrets::kAssistantGroupMonthlyMessagesMember, "group_month");
}

TEST(AssistantEndpointTest, ASpentBudgetRestsUntilNextMonth) {
    WithSite("AssistantBudget", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
        site.Set(Secrets::kAssistantMonthlyBudgetCents, "100");
        site.txn.RunSqlStatement("UPDATE assistant_usage_monthly SET cost_micros = 1000000");
        const Reply reply = site.Say(conversation, "Again");
        EXPECT_EQ(reply.code, 429);
        EXPECT_EQ(reply.json["limit"].Get<std::string>(), "budget");
        EXPECT_GT(reply.json["resets_us"].Get<int64_t>(), 0);
    });
}

TEST(AssistantEndpointTest, APersonIsHashedWithTheirSitesKeyOrItsDatabaseWithoutOne) {
    WithSite("AssistantUserHash", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        const std::string database = site.helper.GetWebApp().GetDatabaseName();
        ASSERT_FALSE(database.empty());
        for (const auto& [siteKey, studio] :
            std::vector<std::pair<std::string, std::string>>{{"studio-one", "studio-one"}, {"", database}}) {
            Tenancy::TenantContext context;
            context.tenantId = 1;
            context.siteKey = siteKey;
            context.status = std::string(DbSchema::kTenantStatusActive);
            site.helper.GetWebApp().SetTenantResolver(
                std::make_shared<Tenancy::FixedTenantResolver>(context), Tenancy::TenancyMode::Fixed);
            site.claude->QueueText("Hello.");
            ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
            EXPECT_EQ(site.claude->GetRequests().back().userId,
                Aws::Sha256Hex("assistant-user:" + studio + ":" + std::to_string(site.person)));
        }
    });
}

TEST(AssistantEndpointTest, AUsedUpAllowanceRestsUntilNextMonth) {
    WithSite("AssistantAllowance", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.Set(Secrets::kAssistantIncludedMessages, "1");
        site.Set(Secrets::kAssistantUserProfileId, "uprof_one");
        site.claude->QueueText("Hello.");
        ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
        EXPECT_EQ(site.claude->GetRequests().back().userProfileId, "uprof_one");
        const Reply reply = site.Say(conversation, "Again");
        EXPECT_EQ(reply.code, 429);
        EXPECT_EQ(reply.json["limit"].Get<std::string>(), "allowance");
        EXPECT_GT(reply.json["resets_us"].Get<int64_t>(), 0);
        EXPECT_EQ(site.claude->GetRequests().size(), 1u);
    });
}

TEST(AssistantEndpointTest, AMessagePastALoweredTotalTellsTheAdmins) {
    WithSite("AssistantLoweredTotal", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        site.claude->QueueText("Hello again.");
        ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
        ASSERT_EQ(site.Say(conversation, "Hi again").code, 200);
        site.Set(Secrets::kAssistantGroupMonthlyMessagesMember, "1");
        ASSERT_EQ(site.Count("admin_alerts"), "0");

        EXPECT_EQ(site.Say(conversation, "And now?").code, 429);
        EXPECT_EQ(site.Count("admin_alerts"), "1");
    });
}

TEST(AssistantEndpointTest, AFullQueueIsBusyAndCostsNothing) {
    WithSite("AssistantBusy", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        const auto before = site.Get("status").json["messages_left"].Get<int64_t>();
        std::binary_semaphore started{0};
        std::binary_semaphore finish{0};
        ASSERT_TRUE(site.Pool()->TrySubmit([&] { started.release(); finish.acquire(); }, [] {}));
        started.acquire();
        ASSERT_TRUE(site.Pool()->TrySubmit([] {}, [] {}));

        crow::request request;
        request.method = crow::HTTPMethod::Post;
        request.url = "/api/assistant/conversations/" + conversation + "/messages";
        request.body = R"({"text":"Hi"})";
        crow::response response;
        site.helper.GetWebApp().GetApp().handle_full(request, response);
        finish.release();
        site.Pool()->WaitUntilIdle();
        EXPECT_EQ(response.code, 503);
        EXPECT_THAT(response.body, HasSubstr("assistant_busy"));
        EXPECT_EQ(site.Count("assistant_messages"), "0");
        EXPECT_EQ(site.Get("status").json["messages_left"].Get<int64_t>(), before);
    });
}

}  // namespace
}  // namespace Endpoints
