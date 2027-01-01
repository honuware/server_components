#include "business_logic/assistant/visitor/assistant_visitor_conversation.h"

#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/visitor/assistant_visitor_tools.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"
#include "util/claude/claude_prices.h"
#include "util/claude/claude_stand_in.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

TEST(AssistantVisitorConversationTest, AVisitorHasNoNamePermissionsOrPersonsId) {
    const AssistantPerson visitor = VisitorAsPerson(TableHelpers::AskerIdOfVisitor(7));
    EXPECT_EQ(visitor.tier, Tier::Visitor);
    EXPECT_LT(visitor.id, 0);
    EXPECT_TRUE(visitor.firstName.empty());
    EXPECT_TRUE(visitor.permissions.empty());
}

struct Visit {
    explicit Visit(Transaction& transaction, TestDatabaseUtil& testDb)
        : txn(transaction),
          db(testDb.GetDatabaseHelper()),
          parts{
              .transactions = MakeTestTransactionProvider(transaction),
              .database = db,
              .secrets = secrets,
              .claude = claude,
              .prices = Claude::kHaiku55Prices,
              .context = MakeVisitorContext(std::make_shared<Assistant::Test::SiteContext>()),
          } {
        AssistantCatalogs catalogs;
        CatalogRoute home;
        home.name = "home";
        home.path = "/";
        catalogs.routes = {home};
        parts.makeTools = [this, catalogs](Transaction&, const AssistantPerson&,
                              std::shared_ptr<PageState> page) {
            return MakeVisitorTools(catalogs, std::move(page), siteTools);
        };
        asker = TableHelpers::AskerIdOfVisitor(
            TableHelpers::AssistantVisitors(db).Acknowledge(txn, "k", "a", 1));
    }
    VisitorTurns Turns() {
        return VisitorTurns(parts, [](const AssistantContextProvider::Studio&) {
            return VisitorTurns::Prompt{"The rules.", "The facts."};
        }, asker);
    }
    TurnReply Say(int64_t conversation, const std::string& text = "Hi") {
        return Turns().AnswerMessage(conversation, text, {}, std::chrono::steady_clock::now() + kLongestTurn);
    }
    std::string Status(int64_t conversation) {
        return TableHelpers::AssistantConversations(db).GetConversation(txn, conversation).at("status");
    }

    Transaction& txn;
    DatabaseHelper db;
    Secrets::Test::SecretsHelperTestPtr secrets = Secrets::Test::MakeTestSecretsHelper();
    std::shared_ptr<Claude::ScriptedClaude> claude = std::make_shared<Claude::ScriptedClaude>();
    std::vector<AssistantTool> siteTools;
    TurnRunner::Parts parts;
    int64_t asker = 0;
};

TEST(AssistantVisitorConversationTest, ChangedToolsStartANewConversationWithTheVisitorsRules) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorChangedTools", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        const int64_t first = visit.Turns().StartConversation(transaction);
        visit.claude->QueueText("Hello.");
        EXPECT_FALSE(visit.Say(first).newConversation);

        AssistantTool find = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
        visit.siteTools = {find};
        visit.claude->QueueText("Hello again.");
        const TurnReply next = visit.Say(first);
        EXPECT_EQ(next.text, "Hello again.");
        EXPECT_TRUE(next.newConversation);
        EXPECT_NE(next.conversationId, first);
        EXPECT_EQ(visit.Status(first), "ended");
        EXPECT_EQ(visit.claude->GetRequests().back().system[0].text, "The rules.");
        EXPECT_THAT(visit.claude->GetRequests().back().toolsJson, HasSubstr("things_find"));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT conversations FROM assistant_usage_monthly WHERE tier = 'visitor'"), "2");
    });
}

// Open, as its last answer stayed under the limit, but without room for another.
TEST(AssistantVisitorConversationTest, AFullChatGoesOnInANewOneWithTheVisitorsRules) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorFull", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        const auto answer = [](int64_t promptTokens) {
            return Assistant::Test::ResponseJson(
                R"([{"type":"text","text":"Hello."}])", "end_turn", promptTokens);
        };
        const int64_t first = visit.Turns().StartConversation(transaction);
        visit.claude->QueueResponse(answer(80'000));
        visit.claude->QueueResponse(answer(89'000));
        visit.Say(first);
        EXPECT_FALSE(visit.Say(first).newConversation) << "there was room";
        EXPECT_EQ(visit.Status(first), "open");

        visit.claude->QueueText("Hello again.");
        const TurnReply next = visit.Say(first);
        EXPECT_EQ(next.text, "Hello again.");
        EXPECT_TRUE(next.newConversation);
        EXPECT_NE(next.conversationId, first);
        EXPECT_EQ(visit.Status(first), "capped");
        EXPECT_EQ(visit.Status(next.conversationId), "open");
        EXPECT_EQ(visit.claude->GetRequests().back().system[0].text, "The rules.");
        EXPECT_EQ(visit.claude->GetRequests().back().messages.size(), 2u);
    });
}

TEST(AssistantVisitorConversationTest, AMessageThatCantBeSentStartsNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorLimitedStart", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        visit.secrets->AddSecret(transaction, Secrets::kAssistantDailyMessagesVisitor, "1");
        const int64_t first = visit.Turns().StartConversation(transaction);
        visit.claude->QueueText("Hello.");
        ASSERT_EQ(visit.Say(first).outcome, TurnReply::Outcome::Answered);
        TableHelpers::AssistantConversations(visit.db).SetStatus(transaction, first, "ended");

        EXPECT_EQ(visit.Say(first).outcome, TurnReply::Outcome::Limited);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM assistant_conversations"), "1");
    });
}

TEST(AssistantVisitorConversationTest, SomeoneElsesConversationIsntThere) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorNotTheirs", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t members = TableHelpers::AssistantConversations(visit.db)
            .AddConversation(transaction, person, "member", "t", "s");
        EXPECT_EQ(visit.Say(members).outcome, TurnReply::Outcome::NotFound);
        EXPECT_EQ(visit.Status(members), "open");
        EXPECT_EQ(visit.Say(members + 1).outcome, TurnReply::Outcome::NotFound);
    });
}

// The runner works out the visitor's tools again for the turn: a set that
// VisitorTurns sent differently would look changed to it, and it can't start a
// visitor's conversation.
TEST(AssistantVisitorConversationTest, ADeferredToolOnASourceWithoutToolSearchIsStillAnswered) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorNoToolSearch", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        AssistantTool find = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
        find.deferred = true;
        visit.siteTools = {find};
        visit.claude->SetOffersToolSearch(false);

        const int64_t first = visit.Turns().StartConversation(transaction);
        visit.claude->QueueText("Hello.");
        const TurnReply reply = visit.Say(first);
        EXPECT_EQ(reply.text, "Hello.");
        EXPECT_FALSE(reply.newConversation);
        EXPECT_EQ(reply.conversationId, first);
        EXPECT_THAT(visit.claude->GetRequests().back().toolsJson, HasSubstr("things_find"));
        EXPECT_THAT(visit.claude->GetRequests().back().toolsJson, Not(HasSubstr("defer_loading")));
    });
}

TEST(AssistantVisitorConversationTest, AToolTheSiteKeepsLoadedIsLoadedForAVisitorToo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorAlwaysLoaded", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        AssistantTool find = Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front();
        find.deferred = true;
        visit.siteTools = {find};
        visit.parts.toolLoading.alwaysLoaded = {find.name};

        const int64_t first = visit.Turns().StartConversation(transaction);
        visit.claude->QueueText("Hello.");
        const TurnReply reply = visit.Say(first);
        EXPECT_EQ(reply.text, "Hello.");
        EXPECT_EQ(reply.conversationId, first);
        EXPECT_THAT(visit.claude->GetRequests().back().toolsJson, Not(HasSubstr("defer_loading")));
    });
}

TEST(AssistantVisitorConversationTest, AVisitorsToolsArePickedTooAndTheSharedTextGoesFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorPick", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        visit.secrets->AddSecretTest(Secrets::kAssistantPickTools, "true");
        visit.siteTools = {Assistant::Test::MakeSiteTools(std::make_shared<Assistant::Test::ToolLog>()).front()};
        visit.parts.toolLoading.areas = {{"things_find", "things"}};
        VisitorTurns turns(visit.parts, [](const AssistantContextProvider::Studio&) {
            return VisitorTurns::Prompt{"The rules.", "The facts.", "For every studio."};
        }, visit.asker);
        const int64_t first = turns.StartConversation(transaction);
        visit.claude->QueueText("things_find");
        visit.claude->QueueText("Hello.");
        const TurnReply reply = turns.AnswerMessage(
            first, "Any mats?", {}, std::chrono::steady_clock::now() + kLongestTurn);
        EXPECT_EQ(reply.text, "Hello.");
        EXPECT_EQ(reply.conversationId, first) << "both send the same tools";
        const auto requests = visit.claude->GetRequests();
        ASSERT_EQ(requests.size(), 2u);
        EXPECT_THAT(requests[0].messages[0].contentJson, HasSubstr("isn't signed in"));
        EXPECT_THAT(requests[1].messages.back().contentJson, HasSubstr("tool_addition"));
        ASSERT_EQ(requests[1].system.size(), 3u);
        EXPECT_EQ(requests[1].system[0].text, "For every studio.");
    });
}

// Whatever happens, a visitor is never talked to with a signed-in person's rules.
TEST(AssistantVisitorConversationTest, TheRunnerCantStartOneOfItsOwnForAVisitor) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorRunnerStart", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        TurnRunner runner(visit.parts, VisitorAsPerson(visit.asker), {});
        EXPECT_THROW(runner.StartConversation(transaction), std::logic_error);
    });
}

// Their conversation begins with a message of ours, which isn't their first words.
TEST(ChatTroubleTest, AVisitorsQuestionAskedAgainInANewChatIsNotedOnTheFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorAskedAgain", [&](Transaction& transaction) {
        Visit visit(transaction, testDb);
        const TableHelpers::AssistantConversationTroubles troubles;
        const int64_t first = visit.Turns().StartConversation(transaction);
        visit.claude->QueueText("I can't say.");
        visit.Say(first, "When is yoga on Saturday?");
        EXPECT_TRUE(troubles.GetTroubles(transaction, first).empty());
        const int64_t second = visit.Turns().StartConversation(transaction);
        visit.claude->QueueText("At 9.");
        visit.Say(second, "when is yoga on saturday");
        EXPECT_EQ(troubles.GetTroubles(transaction, first), std::vector<std::string>{"asked_again"});
        EXPECT_TRUE(troubles.GetTroubles(transaction, second).empty());
    });
}

}  // namespace
}  // namespace Assistant
