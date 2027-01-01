#include "endpoints/visitor_assistant.h"

#include <cstdlib>
#include <functional>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "business_logic/assistant/visitor/assistant_visitor_cookie.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/roles.h"
#include "endpoints/assistant_service.h"
#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/visitor_assistant_service.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/claude/claude_stand_in.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

Assistant::AssistantTool TestTool(const std::string& name) {
    for (Assistant::AssistantTool& tool :
         Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>())) {
        if (tool.name == name) return tool;
    }
    throw std::invalid_argument(name);
}

// things_find, which answers whether the request it runs with is signed in.
class PublicTools : public AssistantToolProvider {
public:
    std::vector<Assistant::AssistantTool> MakeTools(Transaction&, const LiveRequestPtr& live,
        const Assistant::AssistantPerson& visitor) override {
        EXPECT_EQ(visitor.tier, Assistant::Tier::Visitor);
        EXPECT_TRUE(visitor.permissions.empty());
        EXPECT_LT(visitor.id, 0);
        Assistant::AssistantTool tool = TestTool("things_find");
        tool.run = [live](const Json::Value&) {
            crow::response scratch;
            EndpointAuthHelper helper(live->App(), live->Request(), scratch);
            helper.Initialize();
            return Assistant::ToolOutcome::Result(Json::Value(
                Json::JsonObject{{"signed_in", helper.GetSession().IsLoggedIn()}}));
        };
        return {tool};
    }
};

// Everybody signed in, for the other routes.
class MemberTools : public AssistantToolProvider {
public:
    std::vector<Assistant::AssistantTool> MakeTools(
        Transaction&, const LiveRequestPtr&, const Assistant::AssistantPerson&) override {
        return {TestTool("things_find"), TestTool("cart_add")};
    }
};

VisitorAssistantParts MakeVisitorParts() {
    Assistant::AssistantCatalogs catalogs;
    Assistant::CatalogRoute booking;
    booking.name = "book";
    booking.title = "Book a class";
    booking.path = "/book";
    Assistant::CatalogRoute contact;
    contact.name = "contact";
    contact.title = "Contact us";
    contact.path = "/contact";
    catalogs.routes = {booking, contact};
    catalogs.forms = {{"contact_us", "contact", {{"message", Assistant::ValueType::Text, {}}}, {}}};
    return {std::make_shared<PublicTools>(),
        std::make_shared<Assistant::AssistantCatalogs>(std::move(catalogs)),
        [](const Assistant::AssistantContextProvider::Studio&) { return "Published: opens at 9."; },
        "contact_us"};
}

struct Reply {
    int code = 0;
    std::string body;
    Json::Value json;

    std::string Code() const { return json["code"].Get<std::string>(); }
};

// A site with the helpdesk on for visitors, and a browser nobody is signed in on.
struct Site {
    Site(Transaction& transaction, TestDatabaseUtil& testDb, bool install)
        : txn(transaction), database(testDb.GetDatabaseHelper()), helper(transaction, testDb) {
        Set(Secrets::kAssistantEnabledForVisitors, "true");
        Claude::ClaudeConfig config;
        config.source = Claude::Source::StandIn;
        config.workers = 1;
        config.queueSize = 1;
        InstallAssistant(helper.GetWebApp(), config, claude,
            {std::make_shared<MemberTools>(),
                std::make_shared<Assistant::AssistantCatalogs>(Assistant::Test::MakeCatalogs()),
                std::make_shared<Assistant::Test::SiteContext>()});
        if (install) InstallVisitorAssistant(helper.GetWebApp(), config, MakeVisitorParts());
    }

    void Set(std::string_view key, std::string_view value) {
        helper.GetSecretsHelper()->AddSecret(txn, std::string(key), std::string(value));
    }
    Reply Send(crow::HTTPMethod method, const std::string& path, const std::string& body = "",
        const std::string& contentType = "application/json") {
        crow::request request;
        request.method = method;
        request.url = path;
        request.body = body;
        request.remote_ip_address = address;
        if (!viewer.empty()) {
            request.add_header("X-Forwarded-For",
                "10.0.0." + std::to_string(++madeUpAddresses) + ", " + viewer);
        }
        if (!contentType.empty()) request.add_header("Content-Type", contentType);
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        // A turn answers from the assistant's thread.
        helper.GetWebApp().GetService<Assistant::AssistantWorkerPool>()->WaitUntilIdle();
        EXPECT_TRUE(response.is_completed()) << path;
        return {response.code, response.body, Json::Value::FromText(response.body)};
    }
    Reply Get(const std::string& path) {
        return Send(crow::HTTPMethod::Get, "/api/visitor_assistant/" + path);
    }
    Reply Post(const std::string& path, const std::string& body = "{}") {
        return Send(crow::HTTPMethod::Post, "/api/visitor_assistant/" + path, body);
    }
    void GotIt() {
        const int64_t version = Get("status").json["notice"]["version"].Get<int64_t>();
        const Reply reply = Post("notice", R"({"version":)" + std::to_string(version) + "}");
        EXPECT_EQ(reply.code, 200) << reply.body;
    }
    std::string Start() {
        return std::to_string(Post("conversations").json["conversation_id"].Get<int64_t>());
    }
    Reply Say(const std::string& conversation, const std::string& text) {
        return Post("messages", R"({"conversation_id":)" + conversation + R"(,"text":")" + text + R"("})");
    }
    // Another browser, or the same one with its cookies cleared.
    void FreshBrowser() { helper.GetCookieManagerTest()->ClearCookies(); }
    std::string Cookie() const {
        const auto& cookies = helper.GetCookieManagerTest()->GetCookies();
        const auto found = cookies.find(std::string(Assistant::kVisitorCookieName));
        return found == cookies.end() ? "" : found->second;
    }
    void SetCookie(const std::string& value) {
        helper.GetCookieManagerTest()->SetCookie(Assistant::kVisitorCookieName, value, {});
    }
    std::string Count(const std::string& table) {
        return txn.RunSqlStatementReturningOneValue("SELECT COUNT(*) FROM " + table);
    }

    Transaction& txn;
    std::shared_ptr<Claude::ScriptedClaude> claude = std::make_shared<Claude::ScriptedClaude>();
    DatabaseHelper database;
    EndpointTestHelper helper;
    std::string address = "203.0.113.9";
    // Set, each request comes as CloudFront sends on one whose sender wrote an
    // X-Forwarded-For of their own, new every time: this address is added after it.
    std::string viewer;
    int madeUpAddresses = 0;
};

// The cookie asks whether this is a production server.
struct TestServerConfig {
    TestServerConfig() { Auth::ServerConfig::InitializeTestMode(); }
    ~TestServerConfig() { Auth::ServerConfig::Shutdown(); }
};

// A server behind CloudFront, for one test.
class TrustedProxy {
public:
    TrustedProxy() { Set("1"); }
    ~TrustedProxy() { Set(""); }

private:
    // Empty is the same as not set.
    static void Set(const char* value) {
#ifdef _WIN32
        _putenv_s("HONUWARE_TRUST_PROXY", value);
#else
        setenv("HONUWARE_TRUST_PROXY", value, 1);
#endif
    }
};

void WithSite(const char* name, const std::function<void(Site&)>& test, bool install = true) {
    const TestServerConfig config;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Site site(transaction, testDb, install);
        test(site);
    });
}

void ExpectUnavailable(Site& site) {
    const Reply status = site.Get("status");
    EXPECT_EQ(status.code, 200);
    EXPECT_EQ(status.body, R"({"available":false})") << "so there's no launcher";
    for (const char* path : {"routes", "conversations/1"}) {
        const Reply reply = site.Get(path);
        EXPECT_EQ(reply.code, 403) << path;
        EXPECT_EQ(reply.Code(), "assistant_unavailable") << path;
    }
    for (const char* path : {"notice", "conversations", "messages", "feedback"}) {
        const Reply reply = site.Post(path);
        EXPECT_EQ(reply.code, 403) << path;
        EXPECT_EQ(reply.Code(), "assistant_unavailable") << path;
    }
}

TEST(AssistantVisitorEndpointTest, SwitchedOffEveryRouteRefuses) {
    WithSite("VisitorOff", [](Site& site) {
        site.Set(Secrets::kAssistantEnabledForVisitors, "false");
        // The other groups' switches never turn it on.
        site.Set(Secrets::kAssistantEnabledForMembers, "true");
        site.Set(Secrets::kAssistantEnabledForStaff, "true");
        site.Set(Secrets::kAssistantEnabledForAdmins, "true");
        ExpectUnavailable(site);
        EXPECT_EQ(site.Post("end").code, 403);
        EXPECT_EQ(site.Cookie(), "");
    });
}

TEST(AssistantVisitorEndpointTest, AnAppThatListedNothingForVisitorsHasNoneOfIt) {
    WithSite("VisitorNotInstalled", [](Site& site) { ExpectUnavailable(site); }, /*install=*/false);
}

TEST(AssistantVisitorEndpointTest, TheSignedInRoutesStillAnswer401) {
    WithSite("VisitorOther401", [](Site& site) {
        site.GotIt();
        for (const char* path : {"status", "routes", "conversations/1"}) {
            EXPECT_EQ(site.Send(crow::HTTPMethod::Get, "/api/assistant/" + std::string(path)).code, 401);
        }
        for (const char* path : {"notice", "conversations", "conversations/1/messages"}) {
            EXPECT_EQ(site.Send(crow::HTTPMethod::Post, "/api/assistant/" + std::string(path), "{}").code, 401);
        }
    });
}

TEST(AssistantVisitorEndpointTest, SomeoneSignedInHasNoVisitorsHelpdeskButCanEndIt) {
    WithSite("VisitorSignsIn", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        ASSERT_EQ(site.Say(conversation, "Hi").code, 200);

        site.helper.SignInAsNewPerson(site.txn, "member@example.com");
        ExpectUnavailable(site);
        EXPECT_EQ(site.Post("end").json["ended"].Get<int64_t>(), 1);
        EXPECT_EQ(site.Post("end").json["ended"].Get<int64_t>(), 0);

        // Signed out again: what was said is over, and the next message starts fresh.
        const std::string cookie = site.Cookie();
        site.FreshBrowser();
        EXPECT_EQ(site.Post("end").json["ended"].Get<int64_t>(), 0) << "no cookie";
        site.SetCookie(cookie);
        EXPECT_FALSE(site.Get("conversations/" + conversation).json["open"].Get<bool>());
        site.claude->QueueText("Hello again.");
        const Reply next = site.Say(conversation, "Me again");
        ASSERT_EQ(next.code, 200) << next.body;
        EXPECT_TRUE(next.json["new_conversation"].Get<bool>());
        EXPECT_NE(std::to_string(next.json["conversation_id"].Get<int64_t>()), conversation);
        const Claude::MessagesRequest request = site.claude->GetRequests().back();
        EXPECT_THAT(request.system[0].text, HasSubstr("The visitor isn't signed in."));
        EXPECT_THAT(request.messages[0].contentJson, Not(HasSubstr("Hi")));
    });
}

TEST(AssistantVisitorEndpointTest, TheCookieComesWithGotItAndNotBefore) {
    WithSite("VisitorNotice", [](Site& site) {
        const Reply status = site.Get("status");
        EXPECT_TRUE(status.json["available"].Get<bool>());
        EXPECT_TRUE(status.json["notice"]["needed"].Get<bool>());
        EXPECT_THAT(status.json["notice"]["text"].Get<std::string>(), HasSubstr("kept for 7 days"));
        EXPECT_EQ(status.json["retention_days"].Get<int64_t>(), 7);
        EXPECT_EQ(status.json["messages_left"].Get<int64_t>(), 10);
        EXPECT_EQ(site.Cookie(), "");
        for (const char* path : {"conversations", "messages"}) {
            const Reply early = site.Post(path);
            EXPECT_EQ(early.code, 409) << path;
            EXPECT_EQ(early.Code(), "assistant_notice_required") << path;
        }
        EXPECT_EQ(site.Post("notice").code, 400) << "no version";
        EXPECT_EQ(site.Post("notice", R"({"version":0})").Code(), "assistant_notice_changed");
        EXPECT_EQ(site.Cookie(), "");

        site.GotIt();
        const std::string cookie = site.Cookie();
        ASSERT_NE(cookie, "");
        const Auth::CookieProperties& properties = site.helper.GetCookieManagerTest()
            ->GetCookieProperties().at(std::string(Assistant::kVisitorCookieName));
        EXPECT_TRUE(properties.httpOnly);
        EXPECT_EQ(properties.sameSite, Auth::CookieSameSitePolicy::Lax);
        EXPECT_EQ(properties.path, "/api/visitor_assistant");
        EXPECT_EQ(properties.maxAgeInMicros, Assistant::kVisitorCookieLifetimeUs);
        EXPECT_FALSE(site.Get("status").json["notice"]["needed"].Get<bool>());

        // A new version asks again, and it's still the same visitor.
        site.txn.RunSqlStatement("UPDATE assistant_visitors SET notice_version = 0");
        EXPECT_TRUE(site.Get("status").json["notice"]["needed"].Get<bool>());
        EXPECT_EQ(site.Post("conversations").code, 409);
        site.GotIt();
        EXPECT_EQ(site.Cookie(), cookie);
        EXPECT_EQ(site.Count("assistant_visitors"), "1");
        // The address isn't kept as it came.
        EXPECT_EQ(site.txn.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM assistant_visitors WHERE address_key LIKE '%203%113%'"), "0");
    });
}

TEST(AssistantVisitorEndpointTest, AMessageIsAnsweredWithAVisitorsOwnRulesAndTools) {
    WithSite("VisitorMessage", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        site.claude->QueueText("One mat.");
        const Reply reply = site.Post("messages", R"({"conversation_id":)" + conversation
            + R"(,"text":"Any mats?","page":{"route":"book","path":"/book","title":"Book"}})");
        ASSERT_EQ(reply.code, 200) << reply.body;
        EXPECT_EQ(reply.json["text"].Get<std::string>(), "One mat.");
        EXPECT_EQ(reply.json["steps"][0].Get<std::string>(), "Looked up things");
        EXPECT_FALSE(reply.json["new_conversation"].Get<bool>());
        EXPECT_EQ(reply.json["messages_left"].Get<int64_t>(), 9);

        const std::vector<Claude::MessagesRequest> requests = site.claude->GetRequests();
        ASSERT_EQ(requests.size(), 2u);
        ASSERT_EQ(requests[0].system.size(), 2u);
        EXPECT_THAT(requests[0].system[0].text, HasSubstr("The visitor isn't signed in."));
        EXPECT_EQ(requests[0].system[1].text, "Published: opens at 9.");
        for (const char* mine : {"page_open", "page_fill_form", "things_find"}) {
            EXPECT_THAT(requests[0].toolsJson, HasSubstr("\"" + std::string(mine) + "\""));
        }
        for (const char* notMine : {"cart_add", "thing_change", "page_point_to", "page_show_choices"}) {
            EXPECT_THAT(requests[0].toolsJson, Not(HasSubstr(notMine)));
        }
        // Their words, then the time and page; nothing saying they have an account.
        ASSERT_EQ(requests[0].messages.size(), 2u);
        EXPECT_EQ(requests[0].messages[0].role, Claude::Role::User);
        EXPECT_THAT(requests[0].messages[0].contentJson, HasSubstr("Any mats?"));
        EXPECT_THAT(requests[0].messages[1].contentJson, HasSubstr("Page: book"));
        for (const Claude::Message& message : requests[0].messages) {
            EXPECT_THAT(message.contentJson, Not(HasSubstr("About the person signed in")));
        }
        EXPECT_THAT(requests[1].messages.back().contentJson, HasSubstr(R"(signed_in\":false)"))
            << "a visitor's tool runs signed out";

        const Reply reloaded = site.Get("conversations/" + conversation);
        EXPECT_TRUE(reloaded.json["open"].Get<bool>());
        ASSERT_EQ(reloaded.json["messages"].Get<Json::JsonArray>().size(), 2u) << reloaded.body;
        EXPECT_EQ(reloaded.json["messages"][0]["text"].Get<std::string>(), "Any mats?");

        const std::string id = std::to_string(reply.json["message_id"].Get<int64_t>());
        EXPECT_EQ(site.Post("feedback", R"({"message_id":)" + id + R"(,"feedback":"down","note":"No"})").code, 200);
        EXPECT_EQ(site.Get("conversations/" + conversation).json["messages"][1]["feedback"]
                      .Get<std::string>(), "down");
        EXPECT_EQ(site.Post("feedback", R"({"message_id":)" + id + R"(,"feedback":"great"})").code, 400);

        EXPECT_EQ(site.Count("assistant_person_usage_daily"), "0");
        EXPECT_EQ(site.txn.RunSqlStatementReturningOneValue(
            "SELECT messages FROM assistant_usage_monthly WHERE tier = 'visitor'"), "1");
    });
}

TEST(AssistantVisitorEndpointTest, WhatEveryStudioSharesGoesAheadOfThisOnes) {
    WithSite("VisitorShared", [](Site& site) {
        VisitorAssistantParts parts = MakeVisitorParts();
        parts.sharedKnowledge = [] { return std::string("For every studio."); };
        Claude::ClaudeConfig config;
        config.source = Claude::Source::StandIn;
        InstallVisitorAssistant(site.helper.GetWebApp(), config, std::move(parts));
        site.GotIt();
        site.claude->QueueText("Hello.");
        EXPECT_EQ(site.Say(site.Start(), "Hi").code, 200);
        const auto system = site.claude->GetRequests().back().system;
        ASSERT_EQ(system.size(), 3u);
        EXPECT_EQ(system[0].text, "For every studio.");
        EXPECT_EQ(system[0].cache, Claude::CacheLifetime::OneHour);
        EXPECT_EQ(system[2].text, "Published: opens at 9.");
    }, /*install=*/false);
}

TEST(AssistantVisitorEndpointTest, AQuestionItCantAnswerIsPutInTheContactForm) {
    WithSite("VisitorHandOff", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueToolUse("t1", "page_open", R"({"route":"contact","params":[]})");
        site.claude->QueueToolUse("t2", "page_fill_form",
            R"({"form":"contact_us","values":[{"field":"message","value":"Do you have a sauna?"}]})");
        site.claude->QueueText("Check it, then press Send.");
        const Reply reply = site.Say(conversation, "Do you have a sauna?");
        ASSERT_EQ(reply.code, 200) << reply.body;
        const Json::JsonArray& actions = reply.json["actions"].GetArray();
        ASSERT_EQ(actions.size(), 2u);
        EXPECT_EQ(actions[0]["type"].Get<std::string>(), "open_page");
        EXPECT_EQ(actions[0]["path"].Get<std::string>(), "/contact");
        EXPECT_EQ(actions[1]["type"].Get<std::string>(), "fill_form");
        EXPECT_EQ(actions[1]["values"]["message"].Get<std::string>(), "Do you have a sauna?");
        EXPECT_THAT(site.claude->GetRequests()[0].system[0].text,
            HasSubstr("open contact with page_open, then fill in contact_us"));
        EXPECT_THAT(site.Get("routes").body, HasSubstr("\"contact_us\""));
    });
}

TEST(AssistantVisitorEndpointTest, AnotherBrowsersThingsArentThere) {
    WithSite("VisitorOthers", [](Site& site) {
        site.GotIt();
        const std::string mine = site.Cookie();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        const std::string message = std::to_string(
            site.Say(conversation, "Hi").json["message_id"].Get<int64_t>());
        const auto expectNothing = [&] {
            EXPECT_EQ(site.Get("conversations/" + conversation).code, 404);
            EXPECT_EQ(site.Post("feedback",
                R"({"message_id":)" + message + R"(,"feedback":"up"})").code, 404);
        };
        site.FreshBrowser();
        expectNothing();
        site.SetCookie(mine + "x");
        expectNothing();
        EXPECT_EQ(site.Say(conversation, "Hi").code, 409) << "a cookie this site didn't sign";
        site.FreshBrowser();
        site.GotIt();
        expectNothing();
        EXPECT_EQ(site.Say(conversation, "Hi").code, 404);
        EXPECT_EQ(site.claude->GetRequests().size(), 1u);
    });
}

TEST(AssistantVisitorEndpointTest, OnlyAJsonBodyIsTaken) {
    WithSite("VisitorBodies", [](Site& site) {
        const std::string version = std::to_string(
            site.Get("status").json["notice"]["version"].Get<int64_t>());
        // What another site's form could send.
        for (const char* type : {"text/plain", "application/x-www-form-urlencoded", ""}) {
            EXPECT_EQ(site.Send(crow::HTTPMethod::Post, "/api/visitor_assistant/notice",
                R"({"version":)" + version + "}", type).code, 400) << type;
        }
        EXPECT_EQ(site.Cookie(), "");
        site.GotIt();
        const std::string conversation = site.Start();
        for (const std::string& body : {std::string(), std::string("not json"), std::string("[]"),
                 std::string(R"({"text":"Hi"})"), R"({"conversation_id":)" + conversation + "}",
                 R"({"conversation_id":)" + conversation + R"(,"text":")" + std::string(2001, 'a')
                     + R"("})"}) {
            EXPECT_EQ(site.Post("messages", body).code, 400) << body.substr(0, 40);
        }
        EXPECT_TRUE(site.claude->GetRequests().empty());
    });
}

TEST(AssistantVisitorEndpointTest, AFreshCookieFromTheSameAddressIsStillHeldByItsLimit) {
    WithSite("VisitorAddressLimit", [](Site& site) {
        site.Set(Secrets::kAssistantDailyMessagesVisitor, "1");
        const auto send = [&] {
            site.GotIt();
            site.claude->QueueText("Hello.");
            return site.Say(site.Start(), "Hi");
        };
        ASSERT_EQ(send().code, 200);
        const Reply own = site.Say(site.Start(), "Again");
        EXPECT_EQ(own.code, 429);
        EXPECT_EQ(own.json["limit"].Get<std::string>(), "person_day");

        for (int browser = 2; browser <= 3; ++browser) {
            site.FreshBrowser();
            EXPECT_EQ(send().code, 200) << browser;
        }
        site.FreshBrowser();
        EXPECT_EQ(site.Get("status").json["limit"]["limit"].Get<std::string>(), "address_day")
            << "said before they start";
        const Reply address = send();
        EXPECT_EQ(address.code, 429);
        EXPECT_EQ(address.json["limit"].Get<std::string>(), "address_day");
        EXPECT_GT(address.json["resets_us"].Get<int64_t>(), 0);

        // The same browser somewhere else is only held by its own.
        site.address = "198.51.100.7";
        EXPECT_EQ(site.Get("status").json["messages_left"].Get<int64_t>(), 1);
    });
}

TEST(AssistantVisitorEndpointTest, AMadeUpForwardedAddressDoesntGetPastTheAddressLimits) {
    const TrustedProxy proxy;
    WithSite("VisitorForwardedAddress", [](Site& site) {
        site.Set(Secrets::kAssistantDailyMessagesVisitor, "1");
        site.address = "130.176.0.9";  // CloudFront's
        site.viewer = "203.0.113.7";
        const auto send = [&] {
            site.FreshBrowser();
            site.GotIt();
            site.claude->QueueText("Hello.");
            return site.Say(site.Start(), "Hi");
        };
        for (int browser = 1; browser <= 3; ++browser) EXPECT_EQ(send().code, 200) << browser;
        const Reply held = send();
        EXPECT_EQ(held.code, 429) << held.body;
        EXPECT_THAT(held.body, HasSubstr("address_day"));

        // Nor past how many new visitors it may have: those four, and two more.
        const std::string body = R"({"version":)" + std::to_string(
            site.Get("status").json["notice"]["version"].Get<int64_t>()) + "}";
        for (int browser = 5; browser <= 6; ++browser) {
            site.FreshBrowser();
            EXPECT_EQ(site.Post("notice", body).code, 200) << browser;
        }
        site.FreshBrowser();
        EXPECT_EQ(site.Post("notice", body).code, 429);
        EXPECT_EQ(site.Count("assistant_visitors"), "6");

        site.viewer = "198.51.100.7";
        EXPECT_EQ(send().code, 200) << "someone else behind the same proxy";
    });
}

TEST(AssistantVisitorEndpointTest, OneAddressCantKeepMakingVisitors) {
    WithSite("VisitorManyCookies", [](Site& site) {
        site.Set(Secrets::kAssistantDailyMessagesVisitor, "1");
        for (int i = 0; i < 6; ++i) {
            site.FreshBrowser();
            site.GotIt();
        }
        const std::string known = site.Cookie();
        const std::string body = R"({"version":)" + std::to_string(
            site.Get("status").json["notice"]["version"].Get<int64_t>()) + "}";
        site.FreshBrowser();
        const Reply refused = site.Post("notice", body);
        EXPECT_EQ(refused.code, 429);
        EXPECT_EQ(refused.json["limit"].Get<std::string>(), "address_day");
        EXPECT_EQ(site.Cookie(), "");
        site.SetCookie(known);
        EXPECT_EQ(site.Post("notice", body).code, 200) << "not a new one";
        EXPECT_EQ(site.Post("conversations").code, 200);
        EXPECT_EQ(site.Post("conversations").code, 200);
        EXPECT_EQ(site.Post("conversations").code, 429);
    });
}

TEST(AssistantVisitorEndpointTest, TheVisitorsTotalRestsVisitorsAndMembersCarryOn) {
    WithSite("VisitorGroupTotal", [](Site& site) {
        site.Set(Secrets::kAssistantGroupMonthlyMessagesVisitor, "1");
        site.Set(Secrets::kAssistantEnabledForMembers, "true");
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
        EXPECT_EQ(site.Say(conversation, "Again").json["limit"].Get<std::string>(), "group_month");
        EXPECT_EQ(site.Get("status").json["limit"]["limit"].Get<std::string>(), "group_month");

        site.helper.SignInAsNewPerson(site.txn, "member@example.com");
        const Reply member = site.Send(crow::HTTPMethod::Get, "/api/assistant/status");
        EXPECT_TRUE(member.json["limit"].IsNull()) << member.body;
        EXPECT_GT(member.json["messages_left"].Get<int64_t>(), 0);
    });
}

TEST(AssistantVisitorEndpointTest, AVisitorAtTheirMonthlyLimitIsOnTheUsagePage) {
    WithSite("VisitorUsagePage", [](Site& site) {
        site.Set(Secrets::kAssistantMonthlyMessagesVisitor, "1");
        site.GotIt();
        const std::string conversation = site.Start();
        site.claude->QueueText("Hello.");
        ASSERT_EQ(site.Say(conversation, "Hi").code, 200);
        EXPECT_EQ(site.Say(conversation, "Again").json["limit"].Get<std::string>(), "person_month");

        const int64_t admin = site.helper.SignInAsNewPerson(site.txn, "admin@example.com");
        TableHelpers::RoleAssignments(site.database).AddRoleAssignment(site.txn, admin,
            std::stoll(TableHelpers::Roles(site.database)
                .GetRole(site.txn, DbSchema::kRoleNameAdmin).at("id")));
        const Reply usage = site.Send(crow::HTTPMethod::Get, "/api/assistant/usage");
        ASSERT_EQ(usage.code, 200) << usage.body;
        int lines = 0;
        for (const Json::Value& group : usage.json["groups"].GetArray()) {
            const bool visitors = group["tier"].Get<std::string>() == "visitor";
            if (visitors) {
                ++lines;
                EXPECT_EQ(group["messages"].Get<int64_t>(), 1);
                EXPECT_EQ(group["monthly_messages"].Get<int64_t>(), 1);
                EXPECT_EQ(group["people_at_monthly_limit"].Get<int64_t>(), 1);
            } else if (!group["people_at_monthly_limit"].IsNull()) {
                EXPECT_EQ(group["people_at_monthly_limit"].Get<int64_t>(), 0);
            }
        }
        EXPECT_EQ(lines, 1);
    });
}

TEST(AssistantVisitorEndpointTest, AFullQueueIsBusyAndCostsNothing) {
    WithSite("VisitorBusy", [](Site& site) {
        site.GotIt();
        const std::string conversation = site.Start();
        const auto pool = site.helper.GetWebApp().GetService<Assistant::AssistantWorkerPool>();
        std::binary_semaphore started{0};
        std::binary_semaphore finish{0};
        ASSERT_TRUE(pool->TrySubmit([&] { started.release(); finish.acquire(); }, [] {}));
        started.acquire();
        ASSERT_TRUE(pool->TrySubmit([] {}, [] {}));

        crow::request request;
        request.method = crow::HTTPMethod::Post;
        request.url = "/api/visitor_assistant/messages";
        request.add_header("Content-Type", "application/json");
        request.body = R"({"conversation_id":)" + conversation + R"(,"text":"Hi"})";
        crow::response response;
        site.helper.GetWebApp().GetApp().handle_full(request, response);
        finish.release();
        pool->WaitUntilIdle();
        EXPECT_EQ(response.code, 503);
        EXPECT_THAT(response.body, HasSubstr("assistant_busy"));
        EXPECT_EQ(site.Get("status").json["messages_left"].Get<int64_t>(), 10);
    });
}

TEST(AssistantVisitorEndpointTest, InstallingItRefusesWhatNoVisitorMayHave) {
    WithSite("VisitorInstall", [](Site& site) {
        Claude::ClaudeConfig config;
        VisitorAssistantParts parts = MakeVisitorParts();
        parts.tools = nullptr;
        EXPECT_THROW(InstallVisitorAssistant(site.helper.GetWebApp(), config, parts), std::invalid_argument);
        parts = MakeVisitorParts();
        parts.handOffForm = "refunds";
        EXPECT_THROW(InstallVisitorAssistant(site.helper.GetWebApp(), config, parts), std::logic_error);
        parts = MakeVisitorParts();
        parts.catalogs->routes[0].permissions = {"view_reports"};
        EXPECT_THROW(InstallVisitorAssistant(site.helper.GetWebApp(), config, parts), std::logic_error);
        ExpectUnavailable(site);
    }, /*install=*/false);
}

}  // namespace
}  // namespace Endpoints
