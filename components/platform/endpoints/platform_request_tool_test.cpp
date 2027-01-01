#include "endpoints/platform_request_tool.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/assistant_tier.h"
#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_turn_runner.h"
#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/claude/claude_stand_in.h"
#include "util/claude/raw_json.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

class SiteTools : public AssistantToolProvider {
public:
    std::vector<Assistant::AssistantTool> MakeTools(
        Transaction&, const LiveRequestPtr&, const Assistant::AssistantPerson&) override {
        return Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>());
    }
};

AssistantParts SiteParts() {
    return {std::make_shared<SiteTools>(),
        std::make_shared<Assistant::AssistantCatalogs>(Assistant::Test::MakeCatalogs()),
        std::make_shared<Assistant::Test::SiteContext>()};
}

// A site with the assistant on for everyone signed in, and one of its staff
// signed in who has pressed Got it.
struct Site {
    Site(Transaction& transaction, TestDatabaseUtil& testDb)
        : txn(transaction), database(testDb.GetDatabaseHelper()), helper(transaction, testDb) {
        for (std::string_view group : {Secrets::kAssistantEnabledForMembers,
                 Secrets::kAssistantEnabledForStaff, Secrets::kAssistantEnabledForAdmins}) {
            helper.GetSecretsHelper()->AddSecret(txn, std::string(group), "true");
        }
        Claude::ClaudeConfig config;
        config.workers = 1;
        InstallAssistant(helper.GetWebApp(), config, claude, WithPlatformRequests(SiteParts()));
        SignIn("staff@example.com");
        helper.GrantPermissionToPerson(txn, person, "staff_access");
    }

    void SignIn(const std::string& email) {
        person = helper.SignInAsNewPerson(txn, email);
        Post("notice", R"({"version":)" + std::to_string(Assistant::NoticeVersion(Claude::Source::Off)) + "}");
    }
    Json::Value Post(const std::string& path, const std::string& body = "{}") {
        crow::request request;
        request.method = crow::HTTPMethod::Post;
        request.url = "/api/assistant/" + path;
        request.body = body;
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        helper.GetWebApp().GetService<Assistant::AssistantWorkerPool>()->WaitUntilIdle();
        EXPECT_EQ(response.code, 200) << path << " " << response.body;
        return Json::Value::FromText(response.body);
    }
    void Start() { conversation = std::to_string(Post("conversations")["conversation_id"].Get<int64_t>()); }
    // From the booking page, whose title in the browser names a member.
    Json::Value Say(const std::string& words) {
        return Post("conversations/" + conversation + "/messages",
            R"({"text":)" + Claude::JsonString(words)
                + R"(,"page":{"route":"booking","path":"/bookings/7","title":"Mia Member's booking"}})");
    }
    void QueueSend(const std::string& kind, const std::string& messages) {
        claude->QueueToolUse("send" + std::to_string(claude->GetRequests().size()),
            kPlatformRequestToolName, R"({"kind":")" + kind + R"(","messages":)" + messages + "}");
    }
    Json::Value Confirm(const Json::Value& reply) {
        claude->QueueText("They have it.");
        return Post("actions/" + std::to_string(reply["card"]["action_id"].Get<int64_t>()) + "/confirm",
            R"({"page":{"route":"home","path":"/","title":"Elsewhere by now"}})");
    }
    KeyValueTableArray Requests() {
        return txn.RunSqlStatementReturningKeyValueTableArray("SELECT * FROM platform_requests");
    }
    std::string LastToolResult() { return claude->GetRequests().back().messages.back().contentJson; }

    Transaction& txn;
    DatabaseHelper database;
    std::shared_ptr<Claude::ScriptedClaude> claude = std::make_shared<Claude::ScriptedClaude>();
    EndpointTestHelper helper;
    int64_t person = 0;
    std::string conversation;
};

void WithSite(const char* name, const std::function<void(Site&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Site site(transaction, testDb);
        test(site);
    });
}

TEST(PlatformRequestToolTest, OnlyTheirTypedWordsAndThePagesNameAreSent) {
    WithSite("PlatformToolSends", [](Site& site) {
        site.Start();
        site.claude->QueueToolUse("t1", "things_find", R"({"text":"Mia Member, 555-0100"})");
        site.claude->QueueText("Mia Member's number is 555-0100.");
        site.Say("Who is on this booking?");
        site.QueueSend("feature_request", "[1]");
        const Json::Value asked = site.Say("Can it \"text\" them all at once?");

        const Json::Value& card = asked["card"]["card"];
        EXPECT_EQ(card["title"].Get<std::string>(), "Send to the platform team");
        EXPECT_EQ(card["class"].Get<std::string>(), "notifies");
        EXPECT_EQ(card["request"].GetChildren().size(), 3u);
        EXPECT_EQ(card["request"]["kind"].Get<std::string>(), "feature_request");
        EXPECT_EQ(card["request"]["words"].Get<std::string>(), "Can it \"text\" them all at once?");
        EXPECT_EQ(card["request"]["page"].Get<std::string>(), "Your booking");
        const std::string text = card["text"].Get<std::string>();
        for (const char* shown : {"Feature request", "Can it \"text\" them all at once?", "Your booking",
                 "Signed In (staff)", "staff@example.com", "the studio's name"}) {
            EXPECT_THAT(text, HasSubstr(shown)) << "the card shows all that is sent";
        }
        EXPECT_TRUE(site.Requests().empty()) << "nothing goes before Confirm";

        const Json::Value done = site.Confirm(asked);
        EXPECT_EQ(done["answered_card"]["status"].Get<std::string>(), "done");
        const KeyValueTableArray requests = site.Requests();
        ASSERT_EQ(requests.size(), 1u);
        EXPECT_EQ(requests[0].at("words"), "Can it \"text\" them all at once?");
        EXPECT_EQ(requests[0].at("page"), "Your booking") << "the card's page, not where they are now";
        EXPECT_EQ(requests[0].at("kind"), "feature_request");
        EXPECT_EQ(requests[0].at("sender_role"), "staff");
        EXPECT_EQ(requests[0].at("sender_email"), "staff@example.com");
        for (const auto& [column, value] : requests[0]) {
            EXPECT_THAT(value, Not(HasSubstr("Mia"))) << column;
            EXPECT_THAT(value, Not(HasSubstr("555"))) << column;
        }
    });
}

TEST(PlatformRequestToolTest, CancelSendsNothing) {
    WithSite("PlatformToolCancel", [](Site& site) {
        site.Start();
        site.QueueSend("question", "[1]");
        const Json::Value asked = site.Say("Can I close for a day?");
        site.claude->QueueText("All right.");
        site.Post("actions/" + std::to_string(asked["card"]["action_id"].Get<int64_t>()) + "/cancel");
        EXPECT_TRUE(site.Requests().empty());
    });
}

// A button's words are the assistant's own, so they may be a tool's result.
TEST(PlatformRequestToolTest, AChoiceTheyTappedIsNotTheirWords) {
    WithSite("PlatformToolChoices", [](Site& site) {
        site.Start();
        site.claude->QueueToolUse(
            "t1", "page_show_choices", R"({"choices":["Mia Member \u2013 2 PM","Someone else"]})");
        site.claude->QueueText("Which one?");
        site.Say("Move a booking");
        site.QueueSend("question", "[1]");
        site.claude->QueueText("Tell me in your own words.");
        const Json::Value tapped = site.Say("Mia Member \xE2\x80\x93 2 PM");
        EXPECT_TRUE(tapped["card"].IsNull());
        EXPECT_THAT(site.LastToolResult(), HasSubstr("nothing_typed"));

        site.QueueSend("question", "[1,2,3]");
        const Json::Value asked = site.Say("How do I move it?");
        EXPECT_EQ(asked["card"]["card"]["request"]["words"].Get<std::string>(),
            "Move a booking\n\nHow do I move it?");
    });
}

// A conversation that grew too long is over with its buttons still showing, so the
// tap is the first message of a new one, which never offered them.
TEST(PlatformRequestToolTest, AChoiceTappedAfterItsConversationEndedIsNotTheirWords) {
    WithSite("PlatformToolChoicesCapped", [](Site& site) {
        site.Start();
        site.claude->QueueToolUse(
            "t1", "page_show_choices", R"({"choices":["Mia Member \u2013 2 PM","Someone else"]})");
        site.claude->QueueResponse(Assistant::Test::ResponseJson(R"([{"type":"text","text":"Which one?"}])",
            "end_turn", Assistant::kLongestConversationTokens + 1));
        EXPECT_TRUE(site.Say("Move a booking")["conversation_over"].Get<bool>());

        site.QueueSend("question", "[1]");
        site.claude->QueueText("Tell me in your own words.");
        const Json::Value tapped = site.Say("Mia Member \xE2\x80\x93 2 PM");
        ASSERT_TRUE(tapped["new_conversation"].Get<bool>());
        EXPECT_TRUE(tapped["card"].IsNull());
        EXPECT_THAT(site.LastToolResult(), HasSubstr("nothing_typed"));

        site.conversation = std::to_string(tapped["conversation_id"].Get<int64_t>());
        site.QueueSend("question", "[1,2]");
        const Json::Value asked = site.Say("How do I move it?");
        EXPECT_EQ(asked["card"]["card"]["request"]["words"].Get<std::string>(), "How do I move it?");
        site.Confirm(asked);
        const KeyValueTableArray requests = site.Requests();
        ASSERT_EQ(requests.size(), 1u);
        EXPECT_EQ(requests[0].at("words"), "How do I move it?");
    });
}

TEST(PlatformRequestToolTest, TypedWordsCountBackAndKeepTheOrderTheyWereTypedIn) {
    const auto row = [](const char* role, const char* content, const char* text) {
        return KeyValueTable{{"role", role}, {"content_json", content}, {"display_text", text}};
    };
    const KeyValueTableArray rows = {
        row("user", "[]", "First"),
        row("assistant", R"([{"type":"tool_use","name":"page_show_choices",)"
            R"("input":{"choices":[" Mia Member ","No"]}}])", "Which?"),
        row("user", R"([{"type":"tool_result","content":"555-0100"}])", ""),
        row("system", "[]", "A notice"),
        row("user", "[]", "Mia Member"),
        row("assistant", "not json", "All right"),
        row("user", "[]", "Last"),
    };
    EXPECT_EQ(TypedWords(rows, {}, {1}), "Last");
    EXPECT_EQ(TypedWords(rows, {}, {1, 3, 1}), "First\n\nLast") << "a tool's result isn't counted";
    EXPECT_EQ(TypedWords(rows, {}, {2}), "") << "a button, whatever the spaces around its label";
    EXPECT_EQ(TypedWords(rows, {}, {0, 4, -1}), "");
    EXPECT_EQ(TypedWords({}, {}, {1}), "");

    const KeyValueTableArray earlier = {row("assistant",
        R"([{"type":"tool_use","name":"page_show_choices","input":{"choices":["First","No"]}}])", "")};
    EXPECT_EQ(TypedWords(rows, earlier, {1, 3}), "Last") << "a button from an earlier conversation";
}

TEST(PlatformRequestToolTest, MessagesThatArentThereOrAreTooLongAreRefused) {
    WithSite("PlatformToolRefusals", [](Site& site) {
        site.Start();
        const std::string longest(2000, 'a');
        const auto refusedWith = [&](const std::string& messages, const std::string& code) {
            site.QueueSend("question", messages);
            site.claude->QueueText("Hm.");
            const Json::Value reply = site.Say(longest);
            EXPECT_TRUE(reply["card"].IsNull()) << messages;
            EXPECT_THAT(site.LastToolResult(), HasSubstr(code)) << messages;
        };
        refusedWith("[]", "bad_input");
        refusedWith("[0]", "bad_input");
        refusedWith("[-1,1]", "bad_input");
        refusedWith("[50]", "nothing_typed");
        refusedWith("[1,2]", "too_long");  // two of 2,000, and the gap between
        EXPECT_TRUE(site.Requests().empty());
    });
}

TEST(PlatformRequestToolTest, OnlyStaffAndAdminsHaveIt) {
    WithSite("PlatformToolWho", [](Site& site) {
        const auto lastRequest = [&] {
            site.Start();
            site.claude->QueueText("Hello.");
            site.Say("Hi");
            const Claude::MessagesRequest request = site.claude->GetRequests().back();
            std::string system;
            for (const Claude::SystemBlock& block : request.system) system += block.text;
            return std::pair(request.toolsJson, system);
        };
        const auto [staffTools, staffSystem] = lastRequest();
        EXPECT_THAT(staffTools, HasSubstr(kPlatformRequestToolName));
        EXPECT_THAT(staffTools, HasSubstr("things_find")) << "besides the site's own";
        EXPECT_THAT(staffSystem, HasSubstr("Never make up steps"));
        EXPECT_THAT(staffSystem, HasSubstr("The studio opens at 9."));

        site.SignIn("admin@example.com");
        TableHelpers::RoleAssignments(site.database).AddRoleAssignment(site.txn, site.person,
            std::stoll(TableHelpers::Roles(site.database).GetRole(site.txn, DbSchema::kRoleNameAdmin)
                           .at("id")));
        const auto [adminTools, adminSystem] = lastRequest();
        EXPECT_THAT(adminTools, HasSubstr(kPlatformRequestToolName));
        EXPECT_THAT(adminSystem, HasSubstr("Never make up steps"));

        site.SignIn("member@example.com");
        const auto [memberTools, memberSystem] = lastRequest();
        EXPECT_THAT(memberTools, Not(HasSubstr(kPlatformRequestToolName)));
        EXPECT_THAT(memberSystem, Not(HasSubstr("platform")));
        EXPECT_THAT(memberSystem, HasSubstr("The studio opens at 9."));

        // Asked for by name all the same, it isn't theirs.
        site.QueueSend("question", "[1]");
        site.claude->QueueText("I can't.");
        EXPECT_TRUE(site.Say("Send it")["card"].IsNull());
        EXPECT_THAT(site.LastToolResult(), HasSubstr("not_allowed"));
    });
}

TEST(PlatformRequestToolTest, SomeoneWhoIsntStaffAnyMoreCantConfirm) {
    WithSite("PlatformToolDemoted", [](Site& site) {
        site.Start();
        site.QueueSend("question", "[1]");
        const Json::Value asked = site.Say("Can I close for a day?");
        site.txn.RunSqlStatement(
            "DELETE FROM role_assignments WHERE person_id = $1", StringFromInt(site.person));
        EXPECT_EQ(site.Confirm(asked)["answered_card"]["status"].Get<std::string>(), "failed");
        EXPECT_TRUE(site.Requests().empty());
    });
}

// Visitors can't write to the helpdesk yet, so they are asked about directly.
TEST(PlatformRequestToolTest, NeitherVisitorsNorMembersGetAnythingMore) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PlatformToolVisitors", [&](Transaction& transaction) {
        const AssistantParts plain = SiteParts();
        const AssistantParts parts = WithPlatformRequests(SiteParts());
        const auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const Assistant::AssistantContextProvider::Studio studio{
            transaction, testDb.GetDatabaseHelper(), *secrets};
        for (Assistant::Tier tier : Assistant::kTiers) {
            Assistant::AssistantPerson person;
            person.tier = tier;
            const bool more = tier == Assistant::Tier::Staff || tier == Assistant::Tier::Admin;
            EXPECT_EQ(parts.tools->MakeTools(transaction, nullptr, person).size(),
                plain.tools->MakeTools(transaction, nullptr, person).size() + (more ? 1 : 0))
                << Assistant::TierName(tier);
            EXPECT_EQ(parts.context->KnowledgeText(studio, person)
                    == plain.context->KnowledgeText(studio, person), !more)
                << Assistant::TierName(tier);
        }
    });
}

TEST(PlatformRequestToolTest, TheTextEveryStudioSharesIsTheAppsOwn) {
    AssistantParts parts = SiteParts();
    auto context = std::make_shared<Assistant::Test::SiteContext>();
    context->shared = "For every ";
    parts.context = context;
    EXPECT_EQ(WithPlatformRequests(parts).context->SharedText(Assistant::Tier::Admin, {"sell"}), "For every admin");
    EXPECT_EQ(context->sharedPermissions, (std::set<std::string>{"sell"}));
}

TEST(PlatformRequestToolTest, PartsThatAreMissingAreLeftForInstallAssistantToRefuse) {
    AssistantParts parts = SiteParts();
    parts.context = nullptr;
    const auto tools = parts.tools;
    EXPECT_EQ(WithPlatformRequests(parts).tools, tools);
}

}  // namespace
}  // namespace Endpoints
