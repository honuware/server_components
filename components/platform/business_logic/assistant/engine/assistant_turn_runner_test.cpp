#include "business_logic/assistant/engine/assistant_turn_runner.h"

#include <algorithm>
#include <functional>
#include <future>
#include <iostream>
#include <set>
#include <sstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/assistant/engine/assistant_tool_picker.h"
#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "sql_util/table_helpers/admin_alerts.h"
#include "sql_util/table_helpers/assistant_actions.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"
#include "test/src/util/test_transaction_provider.h"
#include "util/aws/aws_signature.h"
#include "util/claude/claude_stand_in.h"
#include "util/claude/raw_json.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Assistant {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;
using Assistant::Test::ResponseJson;
using Assistant::Test::ToolUse;

// The scripted model, checking that nobody holds the database while it's asked.
class WatchedClaude : public Claude::ScriptedClaude {
public:
    Claude::SendResult Send(const Claude::MessagesRequest& request) override {
        if (transactions) EXPECT_EQ(transactions->Open(), 0) << "a transaction is open across a model call";
        if (onSend) onSend();
        return ScriptedClaude::Send(request);
    }
    std::shared_ptr<Assistant::Test::OpenTransactions> transactions;
    std::function<void()> onSend;
};

// One person, one conversation, and everything a turn needs.
struct TurnBench {
    explicit TurnBench(Transaction& transaction, TestDatabaseUtil& testDb)
        : txn(transaction),
          db(testDb),
          transactions(std::make_shared<Assistant::Test::OpenTransactions>(MakeTestTransactionProvider(transaction))) {
        claude->transactions = transactions;
        person.id = testDb.AddPerson(transaction, "turn@example.com", "Ann", "Test", "h");
        person.firstName = "Ann";
        person.permissions = {"change_things"};
        conversation = Runner().StartConversation(transaction);
    }

    TurnRunner Runner() {
        TurnRunner::Parts parts{
            .transactions = transactions,
            .database = db.GetDatabaseHelper(),
            .secrets = secrets,
            .claude = claude,
            .prices = Claude::kHaiku55Prices,
            .context = context,
            .studioKey = "studio-one",
        };
        parts.toolLoading = loading;
        parts.makeTools = [this](Transaction&, const AssistantPerson& who, std::shared_ptr<PageState> page) {
            std::vector<AssistantTool> tools =
                MakePageTools(Assistant::Test::MakeCatalogs().For(who.permissions), std::move(page));
            for (AssistantTool& tool : Assistant::Test::MakeSiteTools(log)) {
                const auto run = tool.run;
                tool.run = [this, run](const Json::Value& input) {
                    EXPECT_EQ(transactions->Open(), 0) << "a transaction is open while a tool runs";
                    if (onTool) onTool();
                    return run(input);
                };
                tool.description += toolNote;
                tool.deferred = marked.count(tool.name) > 0;
                tools.push_back(std::move(tool));
            }
            return tools;
        };
        parts.steadyNow = [this] { return now; };
        return TurnRunner(parts, person, now + kLongestTurn);
    }

    TurnReply Say(const std::string& text) {
        TurnReply reply = Runner().AnswerMessage(conversation, text, page);
        if (reply.conversationId != 0) conversation = reply.conversationId;
        return reply;
    }
    TurnReply Answer(int64_t action, bool confirm) { return Runner().AnswerCard(action, confirm, page); }

    // A card for `text`, waiting.
    TurnReply Card(const std::string& text) {
        claude->QueueToolUse("card_" + text, "thing_change", R"({"text":")" + text + R"("})");
        TurnReply reply = Say("change " + text);
        EXPECT_TRUE(reply.card);
        return reply;
    }

    Claude::MessagesRequest LastRequest() { return claude->GetRequests().back(); }
    // The tool's row for the month: "calls refusals".
    std::string Uses(const std::string& tool) {
        return txn.RunSqlStatementReturningOneValue(
            "SELECT calls || ' ' || refusals FROM assistant_tool_usage_monthly WHERE tool_name = $1", tool);
    }
    // How many tools have a row, in any month.
    std::string UseRows() {
        return txn.RunSqlStatementReturningOneValue("SELECT COUNT(*) FROM assistant_tool_usage_monthly");
    }
    std::string LastContent() { return LastRequest().messages.back().contentJson; }
    std::string Status() { return Field(DbSchema::kAssistantConversationsStatus); }
    std::string Field(std::string_view column) {
        return TableHelpers::AssistantConversations(db.GetDatabaseHelper())
            .GetConversation(txn, conversation).at(std::string(column));
    }
    // How a conversation went wrong, in order; this one's without an id.
    std::vector<std::string> Troubles(int64_t id = 0) {
        return TableHelpers::AssistantConversationTroubles().GetTroubles(txn, id != 0 ? id : conversation);
    }
    std::string ActionStatus(int64_t id) {
        return TableHelpers::AssistantActions(db.GetDatabaseHelper())
            .GetAction(txn, id).at(std::string(DbSchema::kAssistantActionsStatus));
    }

    Transaction& txn;
    TestDatabaseUtil& db;
    std::shared_ptr<Assistant::Test::OpenTransactions> transactions;
    std::shared_ptr<WatchedClaude> claude = std::make_shared<WatchedClaude>();
    std::shared_ptr<Assistant::Test::SiteContext> context = std::make_shared<Assistant::Test::SiteContext>();
    std::shared_ptr<Assistant::Test::ToolLog> log = std::make_shared<Assistant::Test::ToolLog>();
    Secrets::Test::SecretsHelperTestPtr secrets = Secrets::Test::MakeTestSecretsHelper();
    AssistantPerson person;
    PageContext page;
    int64_t conversation = 0;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    std::function<void()> onTool;
    std::string toolNote;
    ToolLoading loading;
    std::set<std::string> marked;  // the site's tools it marks deferred
};

// Everything written to the log while it lives.
class LogCapture {
public:
    LogCapture() : out_(std::cout.rdbuf(buffer_.rdbuf())), err_(std::cerr.rdbuf(buffer_.rdbuf())) {}
    ~LogCapture() {
        std::cout.rdbuf(out_);
        std::cerr.rdbuf(err_);
    }
    // How many times `text` was written.
    int Count(const std::string& text) const {
        const std::string all = buffer_.str();
        int count = 0;
        for (size_t at = all.find(text); at != std::string::npos; at = all.find(text, at + 1)) ++count;
        return count;
    }

private:
    std::ostringstream buffer_;
    std::streambuf* out_;
    std::streambuf* err_;
};

// Claude's search for `query` and what it found, as the API sends them.
std::string ToolSearch(const std::string& id, const std::string& query,
    const std::vector<std::string>& found) {
    std::string references;
    for (const std::string& name : found) {
        references += (references.empty() ? "" : ",");
        references += R"({"type":"tool_reference","tool_name":")" + name + R"("})";
    }
    return R"({"type":"server_tool_use","id":")" + id
        + R"(","name":"tool_search_tool_bm25","input":{"query":")" + query + R"("}},)"
        + R"({"type":"tool_search_tool_result","tool_use_id":")" + id
        + R"(","content":{"type":"tool_search_tool_search_result","tool_references":[)"
        + references + "]}}";
}

// The names of the request's tools, with " deferred" after one that is.
std::vector<std::string> SentTools(const Claude::MessagesRequest& request) {
    std::vector<std::string> names;
    const Json::Value tools = Json::Value::FromText(request.toolsJson);
    for (const Json::Value& tool : tools.GetArray()) {
        const Json::Value* deferred = nullptr;
        names.push_back(tool["name"].Get<std::string>()
            + (tool.HasChild("defer_loading", &deferred) && deferred->Get<bool>() ? " deferred" : ""));
    }
    return names;
}

// Runs `test` with a bench, in a transaction that is undone afterwards.
void WithBench(const char* name, const std::function<void(TurnBench&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        TurnBench bench(transaction, testDb);
        test(bench);
    });
}

// The request as it goes out, without what comes after its last message.
std::string BodyStart(const Claude::MessagesRequest& request) {
    std::string body = Claude::BuildRequestBody(request, "m");
    return body.substr(0, body.size() - 2);
}

TEST(AssistantTurnRunnerTest, WordsGoOutAndTheReplyComesBack) {
    WithBench("TurnWords", [](TurnBench& bench) {
        bench.claude->QueueText("We open at 9.");
        const TurnReply reply = bench.Say("When do you open?");
        EXPECT_EQ(reply.outcome, TurnReply::Outcome::Answered);
        EXPECT_EQ(reply.text, "We open at 9.");
        EXPECT_FALSE(reply.newConversation);
        EXPECT_GT(reply.messageId, 0);
        EXPECT_FALSE(reply.card);

        const Claude::MessagesRequest request = bench.LastRequest();
        ASSERT_EQ(request.messages.size(), 2u);
        EXPECT_EQ(request.messages[0].role, Claude::Role::User) << "the first message is the person's";
        EXPECT_EQ(request.messages[0].contentJson, R"([{"type":"text","text":"When do you open?"}])");
        EXPECT_EQ(request.messages[1].role, Claude::Role::System);
        EXPECT_THAT(request.messages[1].contentJson, HasSubstr("About the person"));
        EXPECT_THAT(request.messages[1].contentJson, HasSubstr("at the studio. Tomorrow is"));
        ASSERT_EQ(request.system.size(), 2u);
        EXPECT_THAT(request.system[0].text, HasSubstr("Test Studio"));
        EXPECT_EQ(request.system[0].cache, Claude::CacheLifetime::None);
        EXPECT_EQ(request.system[1].cache, Claude::CacheLifetime::OneHour);
        EXPECT_TRUE(request.cacheConversation);
        EXPECT_EQ(request.maxTokens, kMostReplyTokens);
        EXPECT_THAT(request.toolsJson, HasSubstr("page_open"));
        EXPECT_THAT(request.toolsJson, Not(HasSubstr("staff_find")));
        EXPECT_NE(bench.Field(DbSchema::kAssistantConversationsCostMicros), "0");

        // The second turn gets a notice, and not the person again.
        bench.claude->QueueText("You're welcome.");
        bench.Say("Thanks");
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr("About the person")));
    });
}

TEST(AssistantTurnRunnerTest, EachRequestBeginsWithTheOneBefore) {
    WithBench("TurnPrefix", [](TurnBench& bench) {
        // Spacing and key order nothing here would write.
        bench.claude->QueueResponse(ResponseJson(
            R"([ {"signature":"s==", "thinking":"hm\u00e9", "type":"thinking"},)"
                + ToolUse("t1", "things_find", R"({ "text" : "mat" })") + "]",
            "tool_use"));
        bench.claude->QueueText("One mat.");
        bench.Say("Any mats?");
        bench.Card("mat");
        bench.claude->QueueText("Never mind then.");
        bench.Say("No, forget it");
        bench.claude->QueueText("Bye.");
        bench.Say("Bye");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 5u);
        for (size_t i = 1; i < requests.size(); ++i) {
            // A message may still grow: a card's result joins the results before it.
            EXPECT_THAT(BodyStart(requests[i]), StartsWith(BodyStart(requests[i - 1]))) << i;
        }
        EXPECT_THAT(BodyStart(requests[1]), HasSubstr(R"( {"signature":"s==", "thinking":"hm\u00e9")"));
    });
}

TEST(AssistantTurnRunnerTest, ToolsRunAndTheirResultsGoBack) {
    WithBench("TurnTools", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson("[" + ToolUse("t1", "things_find", R"({"text":"a"})") + ","
            + ToolUse("t2", "things_find", R"({"text":"b"})") + "]", "tool_use"));
        bench.claude->QueueToolUse("t3", "cart_add", R"({"text":"a"})");
        bench.claude->QueueText("It's in your cart.");
        const TurnReply reply = bench.Say("Book a");
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find a", "things_find b", "cart_add a"));
        EXPECT_THAT(reply.steps, ElementsAre("Looked up things", "Looked up things", "Added it to your cart"));
        ASSERT_EQ(reply.actions.size(), 1u);
        EXPECT_EQ(reply.actions[0].ToString(), R"({"line":"a","type":"add_to_cart"})");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        EXPECT_EQ(requests[1].messages.back().contentJson,
            UserContent({{"t1", R"({"found":"a"})", false}, {"t2", R"({"found":"b"})", false}}, ""));
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT calls FROM assistant_tool_usage_monthly WHERE tool_name = 'things_find'"),
            "2");
    });
}

TEST(AssistantTurnRunnerTest, AToolThatCantRunTellsTheModelAndTheTurnGoesOn) {
    WithBench("TurnToolErrors", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson("[" + ToolUse("t1", "staff_find", R"({"text":"a"})") + ","
            + ToolUse("t2", "things_find", R"({"text":"a","all":true})") + ","
            + ToolUse("t3", "things_find", R"({"text":"boom"})") + "]", "tool_use"));
        bench.claude->QueueText("I couldn't find it.");
        const TurnReply reply = bench.Say("Look");
        EXPECT_EQ(reply.text, "I couldn't find it.");
        EXPECT_THAT(reply.steps, IsEmpty());
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find boom")) << "bad input never runs";
        const std::string results = bench.LastContent();
        EXPECT_THAT(results, HasSubstr("not_allowed"));
        EXPECT_THAT(results, HasSubstr("bad_input"));
        EXPECT_THAT(results, HasSubstr("Something went wrong"));
        EXPECT_THAT(results, Not(HasSubstr("the database said no")));
    });
}

TEST(AssistantTurnRunnerTest, NothingRunsAfterACardAndNothingChangesUntilConfirm) {
    WithBench("TurnConfirm", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"Shall I?"},)"
            + ToolUse("t1", "things_find", R"({"text":"a"})") + ","
            + ToolUse("t2", "thing_change", R"({"text":"a"})") + ","
            + ToolUse("t3", "cart_add", R"({"text":"a"})") + "]", "tool_use"));
        const TurnReply asked = bench.Say("Change a");
        ASSERT_TRUE(asked.card);
        EXPECT_EQ(asked.text, "Shall I?");
        EXPECT_EQ(asked.card->card.ToString(), R"({"title":"Change a"})");
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find a", "card a"));
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
        EXPECT_EQ(bench.Uses("things_find"), "1 0");
        EXPECT_EQ(bench.UseRows(), "1") << "the card isn't counted";

        bench.claude->QueueText("Done, it's changed.");
        const TurnReply done = bench.Answer(asked.card->actionId, true);
        EXPECT_EQ(done.outcome, TurnReply::Outcome::Answered);
        EXPECT_EQ(done.text, "Done, it's changed.");
        EXPECT_EQ(done.cardStatus, "done");
        EXPECT_THAT(done.steps, ElementsAre("Changed it"));
        EXPECT_THAT(bench.log->calls, Contains("thing_change a").Times(1));
        EXPECT_EQ(bench.ActionStatus(asked.card->actionId), "done");
        EXPECT_EQ(bench.Uses("thing_change"), "1 0") << "once, not for its card too";
        // Every call has its result, in one message.
        const std::string results = bench.LastContent();
        for (const char* id : {"t1", "t2", "t3"}) {
            EXPECT_THAT(results, HasSubstr(std::string("\"tool_use_id\":\"") + id));
        }
        EXPECT_THAT(results, HasSubstr("A card is waiting"));

        // Pressed twice: once is all it runs.
        EXPECT_EQ(bench.Answer(asked.card->actionId, true).outcome, TurnReply::Outcome::CardAnswered);
        EXPECT_EQ(bench.Answer(asked.card->actionId, false).outcome, TurnReply::Outcome::CardAnswered);
        EXPECT_THAT(bench.log->calls, Contains("thing_change a").Times(1));
    });
}

TEST(AssistantTurnRunnerTest, ACancelledCardChangesNothingAndTheTurnGoesOn) {
    WithBench("TurnCancel", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bench.claude->QueueText("No problem.");
        const TurnReply reply = bench.Answer(asked.card->actionId, false);
        EXPECT_EQ(reply.text, "No problem.");
        EXPECT_EQ(reply.cardStatus, "cancelled");
        EXPECT_THAT(bench.log->calls, Not(Contains("thing_change a")));
        EXPECT_THAT(bench.LastContent(), HasSubstr("pressed Cancel"));
        EXPECT_EQ(bench.UseRows(), "0") << "nothing was done";
    });
}

TEST(AssistantTurnRunnerTest, TypingInsteadCancelsTheCard) {
    WithBench("TurnTypedOver", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bench.claude->QueueText("Then I won't.");
        EXPECT_EQ(bench.Say("Actually, what time is it?").text, "Then I won't.");
        EXPECT_EQ(bench.ActionStatus(asked.card->actionId), "cancelled");
        const Claude::MessagesRequest request = bench.LastRequest();
        const auto blocks = Claude::RawElements(request.messages[request.messages.size() - 2].contentJson);
        ASSERT_TRUE(blocks);
        ASSERT_EQ(blocks->size(), 2u);
        EXPECT_THAT(std::string((*blocks)[0]), HasSubstr("wrote something else"));
        EXPECT_THAT(std::string((*blocks)[0]), Not(HasSubstr("what time")))
            << "a result never holds the person's words";
        EXPECT_EQ((*blocks)[1], R"({"type":"text","text":"Actually, what time is it?"})");
        EXPECT_EQ(request.messages.back().role, Claude::Role::System);
        EXPECT_EQ(bench.Answer(asked.card->actionId, true).outcome, TurnReply::Outcome::CardAnswered);
        EXPECT_THAT(bench.log->calls, Not(Contains("thing_change a")));
    });
}

TEST(AssistantTurnRunnerTest, ACardExpiresAfterTenMinutes) {
    WithBench("TurnExpired", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bench.txn.RunSqlStatement("UPDATE assistant_actions SET created_us = created_us - $1::bigint",
            StringFromInt(kCardLifeUs));
        EXPECT_EQ(bench.Answer(asked.card->actionId, true).outcome, TurnReply::Outcome::CardExpired);
        EXPECT_EQ(bench.ActionStatus(asked.card->actionId), "expired");
        EXPECT_THAT(bench.log->calls, Not(Contains("thing_change a")));
        bench.claude->QueueText("It expired.");
        bench.Say("Did it work?");
        const Claude::MessagesRequest request = bench.LastRequest();
        EXPECT_THAT(request.messages[request.messages.size() - 2].contentJson, HasSubstr("card expired"));
    });
}

TEST(AssistantTurnRunnerTest, APermissionTakenAwayBeforeConfirmStopsIt) {
    WithBench("TurnPermission", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bench.person.permissions.clear();
        bench.claude->QueueText("You can't do that any more.");
        const TurnReply reply = bench.Answer(asked.card->actionId, true);
        EXPECT_EQ(reply.cardStatus, "failed");
        EXPECT_FALSE(reply.cardMessage.empty());
        EXPECT_THAT(bench.log->calls, Not(Contains("thing_change a")));
        EXPECT_EQ(bench.ActionStatus(asked.card->actionId), "failed");
        EXPECT_EQ(bench.Uses("thing_change"), "1 1");
    });
}

TEST(AssistantTurnRunnerTest, ARefusedConfirmSaysWhy) {
    WithBench("TurnRefusedConfirm", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("refuse");
        bench.claude->QueueText("It has closed.");
        const TurnReply reply = bench.Answer(asked.card->actionId, true);
        EXPECT_EQ(reply.cardStatus, "failed");
        EXPECT_EQ(reply.cardMessage, "It closed.");
        EXPECT_EQ(bench.Uses("thing_change"), "1 1");
    });
}

TEST(AssistantTurnRunnerTest, AConfirmToolWithNothingToConfirmAnswersAtOnce) {
    WithBench("TurnNoCard", [](TurnBench& bench) {
        bench.claude->QueueToolUse("t1", "thing_change", R"({"text":"nothing"})");
        bench.claude->QueueText("It already is.");
        const TurnReply reply = bench.Say("Change nothing");
        EXPECT_FALSE(reply.card);
        EXPECT_THAT(bench.LastContent(), HasSubstr("already"));
        EXPECT_EQ(bench.Uses("thing_change"), "1 0") << "no Confirm will come to count it";
    });
}

TEST(AssistantTurnRunnerTest, SomeoneElsesConversationAndCardArentThere) {
    WithBench("TurnOthers", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bench.person.id = bench.db.AddPerson(bench.txn, "other@example.com", "Bo", "Test", "h");
        EXPECT_EQ(bench.Runner().AnswerMessage(bench.conversation, "hi", {}).outcome,
            TurnReply::Outcome::NotFound);
        EXPECT_EQ(bench.Answer(asked.card->actionId, true).outcome, TurnReply::Outcome::NotFound);
        EXPECT_EQ(bench.ActionStatus(asked.card->actionId), "pending");
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
    });
}

TEST(AssistantTurnRunnerTest, TheEighthCallHasToAnswer) {
    WithBench("TurnCalls", [](TurnBench& bench) {
        for (int i = 1; i <= 8; ++i) {
            bench.claude->QueueToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        const TurnReply reply = bench.Say("Look again and again");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 8u);
        EXPECT_EQ(requests[6].toolChoice, Claude::ToolChoice::Auto);
        EXPECT_EQ(requests[7].toolChoice, Claude::ToolChoice::None);
        EXPECT_THAT(reply.text, HasSubstr("more steps"));
        EXPECT_EQ(bench.log->calls.size(), 7u);
        // The conversation can still go on.
        bench.claude->QueueText("Yes?");
        EXPECT_EQ(bench.Say("Hello").text, "Yes?");
    });
}

TEST(AssistantTurnRunnerTest, TheThirteenthToolCallIsntRun) {
    WithBench("TurnToolCap", [](TurnBench& bench) {
        std::string calls = "[";
        for (int i = 1; i <= 13; ++i) {
            calls += (i > 1 ? "," : "") + ToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        bench.claude->QueueResponse(ResponseJson(calls + "]", "tool_use"));
        bench.claude->QueueText("Here's what I have.");
        EXPECT_EQ(bench.Say("Everything").text, "Here's what I have.");
        EXPECT_EQ(bench.log->calls.size(), 12u);
        EXPECT_THAT(bench.LastContent(), HasSubstr("Too many tool calls"));
        EXPECT_EQ(bench.LastRequest().toolChoice, Claude::ToolChoice::None);
    });
}

TEST(AssistantTurnRunnerTest, ATurnStopsBeforeItsTwentyFiveSeconds) {
    WithBench("TurnDeadline", [](TurnBench& bench) {
        const auto deadline = bench.now + std::chrono::seconds(25);
        bench.onTool = [&] { bench.now += std::chrono::seconds(24); };
        bench.claude->QueueResponse(ResponseJson("[" + ToolUse("t1", "things_find", R"({"text":"a"})") + ","
            + ToolUse("t2", "things_find", R"({"text":"b"})") + "]", "tool_use"));
        EXPECT_THAT(bench.Say("Slow").text, HasSubstr("took too long"));
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find a"));
        ASSERT_EQ(bench.claude->GetRequests().size(), 1u);
        EXPECT_EQ(bench.claude->GetRequests()[0].deadline, deadline);

        bench.claude->QueueFailure(Claude::Failure::DeadlinePassed);
        EXPECT_THAT(bench.Say("Slower").text, HasSubstr("took too long"));
    });
}

TEST(AssistantTurnRunnerTest, ARefusalEndsTheConversationAndItsWordsAreLeftBehind) {
    WithBench("TurnRefusal", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson("[]", "refusal"));
        const int64_t first = bench.conversation;
        const TurnReply refused = bench.Say("something awful");
        EXPECT_EQ(refused.text, "I can only help with Test Studio and this website.");
        EXPECT_TRUE(refused.conversationOver);
        EXPECT_EQ(bench.Status(), "ended");
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT refusals FROM assistant_usage_monthly WHERE tier = 'member'"), "1");

        bench.claude->QueueText("Hello.");
        const TurnReply next = bench.Say("Hello");
        EXPECT_TRUE(next.newConversation);
        EXPECT_NE(next.conversationId, first);
        EXPECT_THAT(BodyStart(bench.LastRequest()), Not(HasSubstr("awful")));
    });
}

TEST(AssistantTurnRunnerTest, AnAnswerCutShortSaysSoAndItsToolIsntRun) {
    WithBench("TurnMaxTokens", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"First,"},)"
            + ToolUse("t1", "cart_add", R"({"text":"a"})") + "]", "max_tokens"));
        EXPECT_THAT(bench.Say("Everything").text, HasSubstr("First,\n\nI ran out of room, ask me again"));
        EXPECT_THAT(bench.log->calls, IsEmpty());
        bench.claude->QueueText("OK.");
        EXPECT_EQ(bench.Say("Less").text, "OK.");
        EXPECT_THAT(BodyStart(bench.LastRequest()), Not(HasSubstr("tool_use\",\"id\":\"t1")));
    });
}

TEST(AssistantTurnRunnerTest, AChangedToolListStartsANewConversationAndAChangedStudioDoesnt) {
    WithBench("TurnTools", [](TurnBench& bench) {
        bench.context->knowledge = "The studio opens at 10.";
        bench.claude->QueueText("At 9.");
        EXPECT_FALSE(bench.Say("When?").newConversation);
        EXPECT_THAT(bench.LastRequest().system[1].text, HasSubstr("at 9")) << "frozen when it started";

        const TurnReply asked = bench.Card("a");
        const int64_t old = bench.conversation;
        bench.toolNote = " New wording.";
        bench.claude->QueueText("At 10.");
        const TurnReply reply = bench.Say("When now?");
        EXPECT_TRUE(reply.newConversation);
        EXPECT_NE(reply.conversationId, old);
        EXPECT_THAT(bench.LastRequest().toolsJson, HasSubstr("New wording."));
        EXPECT_THAT(bench.LastRequest().system[1].text, HasSubstr("at 10"));
        EXPECT_EQ(bench.ActionStatus(asked.card->actionId), "cancelled");
    });
}

TEST(AssistantTurnRunnerTest, AMessagePastALimitReachesNoModel) {
    WithBench("TurnLimits", [](TurnBench& bench) {
        bench.secrets->AddSecret(bench.txn, Secrets::kAssistantDailyMessagesMember, "1");
        bench.claude->QueueText("Hi.");
        EXPECT_EQ(bench.Say("Hi").messagesLeft, 0);
        const TurnReply reply = bench.Say("Hi again");
        EXPECT_EQ(reply.outcome, TurnReply::Outcome::Limited);
        EXPECT_EQ(reply.limit.limit, Limit::PersonDay);
        EXPECT_GT(reply.limit.resetsUs, 0);
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
    });
}

TEST(AssistantTurnRunnerTest, AMessagePastALoweredTotalTellsTheAdmins) {
    WithBench("TurnLoweredTotal", [](TurnBench& bench) {
        bench.claude->QueueText("Hi.");
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        bench.Say("Hi again");
        bench.secrets->AddSecret(bench.txn, Secrets::kAssistantGroupMonthlyMessagesMember, "1");
        TableHelpers::AdminAlerts alerts(bench.db.GetDatabaseHelper());
        ASSERT_THAT(alerts.GetAdminAlertsSince(bench.txn, 0), IsEmpty());

        EXPECT_EQ(bench.Say("And now?").limit.limit, Limit::GroupMonth);
        EXPECT_EQ(alerts.GetAdminAlertsSince(bench.txn, 0).size(), 1u);
    });
}

TEST(AssistantTurnRunnerTest, OneTurnAtATime) {
    WithBench("TurnOneAtATime", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bool tried = false;
        bench.claude->onSend = [&] {
            if (tried) return;
            tried = true;
            const TurnReply second = bench.Runner().AnswerMessage(bench.conversation, "And?", {});
            EXPECT_EQ(second.limit.limit, Limit::StillAnswering);
            // The card was cancelled by the message being answered.
            EXPECT_EQ(bench.Answer(asked.card->actionId, true).outcome, TurnReply::Outcome::CardAnswered);
        };
        bench.claude->QueueText("One.");
        EXPECT_EQ(bench.Say("Hi").text, "One.");
        EXPECT_TRUE(tried);
    });
}

// A card waiting for an answer, and a message and a Confirm that arrive together,
// each on its own connection to a scratch database: a test's one transaction
// can't wait for itself, and rows it hasn't committed can't be seen by another.
struct Race {
    using Turn = std::function<TurnReply(TurnRunner&)>;

    Race() {
        // What an earlier test committed stays, so each has a person of its own.
        static int people = 0;
        const std::string email = "race" + std::to_string(++people) + "@example.com";
        person.permissions = {"change_things"};
        connections->RunInTransaction([&](Transaction& transaction) {
            person.id = TestDatabaseUtil().AddPerson(transaction, email, "Ann", "Test", "h");
            conversation = Runner().StartConversation(transaction);
        });
        claude->QueueToolUse("t1", "thing_change", R"({"text":"a"})");
        action = Runner().AnswerMessage(conversation, "Change a", {}).card.value().actionId;
    }

    // `inFirst` runs in the turn's first transaction, as its tools are made.
    TurnRunner Runner(std::function<void()> inFirst = {}) {
        TurnRunner::Parts parts{
            .transactions = connections,
            .database = database,
            .secrets = secrets,
            .claude = claude,
            .prices = Claude::kHaiku55Prices,
            .context = std::make_shared<Assistant::Test::SiteContext>(),
        };
        parts.makeTools = [this, inFirst](Transaction&, const AssistantPerson&, std::shared_ptr<PageState>) {
            if (inFirst) inFirst();
            return Assistant::Test::MakeSiteTools(log);
        };
        return TurnRunner(parts, person, std::chrono::steady_clock::now() + kLongestTurn);
    }

    // Whether another connection comes to wait for a lock within ten seconds.
    bool SomeoneWaits() {
        for (int i = 0; i < 1000; ++i) {
            std::string waiting;
            connections->RunInTransaction([&](Transaction& transaction) {
                waiting = transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM pg_stat_activity "
                    "WHERE datname = current_database() AND wait_event_type = 'Lock'");
            });
            if (waiting != "0") return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    // Starts `first`, and `second` while the first's first transaction is open.
    // That one goes on once the second waits for it, and its model answers only
    // when the second is over. Either throws what its turn threw.
    std::pair<TurnReply, TurnReply> Run(const Turn& first, const Turn& second) {
        std::promise<void> inside;
        std::promise<void> secondOver;
        const std::shared_future<void> over = secondOver.get_future().share();
        claude->onSend = [over] { over.wait_for(std::chrono::seconds(15)); };
        std::future<TurnReply> one = std::async(std::launch::async, [&] {
            TurnRunner runner = Runner([&] {
                inside.set_value();
                EXPECT_TRUE(SomeoneWaits());
            });
            return first(runner);
        });
        inside.get_future().wait_for(std::chrono::seconds(10));
        std::future<TurnReply> two = std::async(std::launch::async, [&] {
            TurnRunner runner = Runner();
            return second(runner);
        });
        two.wait();
        secondOver.set_value();
        one.wait();
        return {one.get(), two.get()};
    }

    int Changes() const {
        return static_cast<int>(std::count(log->calls.begin(), log->calls.end(), "thing_change a"));
    }

    DatabaseHelper database = GlobalDatabaseTestSupport::GetInstance().EnsureNamedDatabase(
        "test_honuware_assistant_race", GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo());
    std::shared_ptr<PooledTransactionProvider> connections =
        std::make_shared<PooledTransactionProvider>(database.GetDatabaseName(), /*maxConnections=*/3);
    std::shared_ptr<WatchedClaude> claude = std::make_shared<WatchedClaude>();
    std::shared_ptr<Assistant::Test::ToolLog> log = std::make_shared<Assistant::Test::ToolLog>();
    Secrets::Test::SecretsHelperTestPtr secrets = Secrets::Test::MakeTestSecretsHelper();
    AssistantPerson person;
    int64_t conversation = 0;
    int64_t action = 0;
};

TEST(AssistantTurnRunnerTest, AMessageSentWhileACardIsConfirmedHearsStillAnswering) {
    Race race;
    race.claude->QueueText("Changed.");
    const auto [confirmed, sent] = race.Run(
        [&](TurnRunner& runner) { return runner.AnswerCard(race.action, true, {}); },
        [&](TurnRunner& runner) { return runner.AnswerMessage(race.conversation, "Wait", {}); });
    EXPECT_EQ(confirmed.outcome, TurnReply::Outcome::Answered);
    EXPECT_EQ(confirmed.cardStatus, "done");
    EXPECT_EQ(confirmed.text, "Changed.");
    EXPECT_EQ(sent.outcome, TurnReply::Outcome::Limited);
    EXPECT_EQ(sent.limit.limit, Limit::StillAnswering);
    EXPECT_EQ(race.Changes(), 1);
}

TEST(AssistantTurnRunnerTest, AConfirmPressedWhileAMessageIsSentFindsTheCardCancelled) {
    Race race;
    race.claude->QueueText("Then I won't.");
    const auto [sent, confirmed] = race.Run(
        [&](TurnRunner& runner) { return runner.AnswerMessage(race.conversation, "Wait", {}); },
        [&](TurnRunner& runner) { return runner.AnswerCard(race.action, true, {}); });
    EXPECT_EQ(sent.outcome, TurnReply::Outcome::Answered);
    EXPECT_EQ(sent.text, "Then I won't.");
    EXPECT_EQ(confirmed.outcome, TurnReply::Outcome::CardAnswered);
    EXPECT_EQ(race.Changes(), 0);
}

TEST(AssistantTurnRunnerTest, AModelThatCantBeReachedLeavesAConversationThatWorks) {
    WithBench("TurnFailure", [](TurnBench& bench) {
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        EXPECT_THAT(bench.Say("Hi").text, HasSubstr("can't answer right now"));
        bench.claude->QueueText("Hello.");
        EXPECT_EQ(bench.Say("Hi?").text, "Hello.");
        const std::vector<Claude::Message> messages = bench.LastRequest().messages;
        ASSERT_EQ(messages.size(), 5u);
        EXPECT_EQ(messages[2].role, Claude::Role::Assistant);
    });
}

TEST(AssistantTurnRunnerTest, ATurnThatDiedIsClosedByTheNextMessage) {
    WithBench("TurnDied", [](TurnBench& bench) {
        bench.claude->onSend = [] { throw std::runtime_error("the server stopped"); };
        EXPECT_THROW(bench.Say("Hi"), std::runtime_error);
        bench.claude->onSend = nullptr;
        bench.claude->QueueText("Hello.");
        // Not "Still answering": whatever happens, the turn is over.
        EXPECT_EQ(bench.Say("Anyone?").text, "Hello.");
        const std::vector<Claude::Message> messages = bench.LastRequest().messages;
        ASSERT_EQ(messages.size(), 5u);
        EXPECT_EQ(messages[2].role, Claude::Role::Assistant)
            << "the API takes no user message straight after a system one";
        EXPECT_THAT(messages[2].contentJson, HasSubstr("didn't get to finish"));
    });
}

TEST(AssistantTurnRunnerTest, AnEmptyAnswerIsNeverStoredAsOne) {
    WithBench("TurnEmpty", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        EXPECT_FALSE(bench.Say("Hi").text.empty());
        bench.claude->QueueToolUse("t1", "cart_add", R"({"text":"a"})");
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        EXPECT_THAT(bench.Say("Book a").text, HasSubstr("something went wrong"))
            << "asked for words once, and no more";
        bench.claude->QueueText("Yes.");
        bench.Say("Really?");
        EXPECT_THAT(BodyStart(bench.LastRequest()), Not(HasSubstr(R"("content":[])")));
    });
}

TEST(AssistantTurnRunnerTest, AModelThatStopsWithoutAWordIsAskedForOne) {
    WithBench("TurnWordless", [](TurnBench& bench) {
        bench.claude->QueueToolUse("t1", "cart_add", R"({"text":"a"})");
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        bench.claude->QueueText("It's 20 dollars, and it's in your cart.");
        const TurnReply reply = bench.Say("How much is a?");
        EXPECT_EQ(reply.text, "It's 20 dollars, and it's in your cart.");
        EXPECT_EQ(reply.actions.size(), 1u);
        const Claude::MessagesRequest last = bench.LastRequest();
        EXPECT_EQ(last.toolChoice, Claude::ToolChoice::None);
        EXPECT_EQ(last.messages.back().role, Claude::Role::System);
        EXPECT_THAT(last.messages.back().contentJson, HasSubstr("has read nothing from you yet"));
        bench.claude->QueueText("Yes.");
        bench.Say("Really?");
        EXPECT_THAT(BodyStart(bench.LastRequest()), HasSubstr("has read nothing from you yet"))
            << "the next request begins with this one";
    });
}

TEST(AssistantTurnRunnerTest, WordsSaidWhileOpeningAPageArePartOfTheAnswer) {
    WithBench("TurnWordsBeside", [](TurnBench& bench) {
        const auto beside = [&](const std::string& id, const std::string& words, const std::string& tool) {
            bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":")" + words + R"("},)"
                + ToolUse(id, tool, R"({"text":"a"})") + "]", "tool_use"));
        };
        beside("t1", "You'd get 160 dollars back.", "cart_add");
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        const TurnReply blank = bench.Say("How much?");
        EXPECT_EQ(blank.text, "You'd get 160 dollars back.");
        EXPECT_NE(blank.messageId, 0);
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT display_text FROM assistant_messages WHERE id = $1", std::to_string(blank.messageId)),
            "You'd get 160 dollars back.") << "a thumb goes to the words";

        beside("t2", "It opens at 9.", "cart_add");
        bench.claude->QueueText("The page is open.");
        EXPECT_EQ(bench.Say("When?").text, "It opens at 9.\n\nThe page is open.");

        // Words beside a lookup only say what it's about to do.
        beside("t3", "Let me look.", "things_find");
        bench.claude->QueueText("There are two.");
        EXPECT_EQ(bench.Say("How many?").text, "There are two.");

        beside("t4", "It costs 5 dollars.", "cart_add");
        beside("t5", "This changes it.", "thing_change");
        const TurnReply card = bench.Say("Change it");
        EXPECT_TRUE(card.card);
        EXPECT_EQ(card.text, "It costs 5 dollars.\n\nThis changes it.");
    });
}

// One response of words, then calls of the tools with input "a", ids "<id>0" on.
std::string WordsBeside(const std::string& id, const std::string& words,
    const std::vector<std::string>& tools) {
    std::string blocks = R"([{"type":"text","text":")" + words + R"("})";
    for (size_t i = 0; i < tools.size(); ++i) {
        blocks += "," + ToolUse(id + std::to_string(i), tools[i], R"({"text":"a"})");
    }
    return ResponseJson(blocks + "]", "tool_use");
}

constexpr const char* kNoteStart = "(A note from the website, not from the person.)";

TEST(AssistantTurnRunnerTest, WordsBesideCallsThatOnlyActedAreFollowedByANoteThatTheyreKept) {
    WithBench("TurnKeptNote", [](TurnBench& bench) {
        bench.claude->QueueResponse(WordsBeside("t", "It opens at 9.", {"cart_add", "cart_add"}));
        bench.claude->QueueText("Bring a mat.");
        const TurnReply reply = bench.Say("When?");
        EXPECT_EQ(reply.text, "It opens at 9.\n\nBring a mat.") << "what is new comes after";

        // One message: the results, then the note.
        const std::vector<Claude::Message> messages = bench.LastRequest().messages;
        EXPECT_EQ(messages.back().role, Claude::Role::User);
        EXPECT_EQ(messages[messages.size() - 2].role, Claude::Role::Assistant);
        const auto blocks = Claude::RawElements(messages.back().contentJson);
        ASSERT_TRUE(blocks);
        ASSERT_EQ(blocks->size(), 3u);
        EXPECT_THAT(std::string((*blocks)[0]), HasSubstr("tool_result"));
        EXPECT_THAT(std::string((*blocks)[1]), HasSubstr("tool_result"));
        EXPECT_THAT(std::string((*blocks)[2]), HasSubstr(kNoteStart));
        EXPECT_THAT(std::string((*blocks)[2]), HasSubstr("already part of your reply"));

        // The person's next message changes nothing before it.
        bench.claude->QueueText("Yes.");
        bench.Say("Really?");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u);
        for (size_t i = 1; i < requests.size(); ++i) {
            EXPECT_THAT(BodyStart(requests[i]), StartsWith(BodyStart(requests[i - 1]))) << i;
        }

        // Nor does the person ever see it.
        EXPECT_THAT(reply.text, Not(HasSubstr("note from the website")));
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM assistant_messages WHERE STRPOS(content_json, $1) > 0", kNoteStart), "1");
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT display_text FROM assistant_messages WHERE STRPOS(content_json, $1) > 0", kNoteStart), "");
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM assistant_messages WHERE STRPOS(display_text, $1) > 0", kNoteStart), "0");
    });
}

TEST(AssistantTurnRunnerTest, AModelThatAddsNothingToWhatItSaidIsntAskedAgain) {
    WithBench("TurnNothingNew", [](TurnBench& bench) {
        bench.claude->QueueResponse(WordsBeside("t", "It opens at 9.", {"cart_add"}));
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        const TurnReply reply = bench.Say("When?");
        EXPECT_EQ(reply.text, "It opens at 9.");
        EXPECT_EQ(bench.claude->GetRequests().size(), 2u);
        EXPECT_THAT(bench.LastContent(), HasSubstr(kNoteStart));
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM assistant_messages WHERE display_text = 'Done.'"), "0");
    });
}

TEST(AssistantTurnRunnerTest, WithoutWordsOrWithALookupTheResultsGoBackAlone) {
    WithBench("TurnNoNote", [](TurnBench& bench) {
        const auto resultsAlone = [&bench](const std::vector<std::string>& ids) {
            const std::string content = bench.LastContent();  // the blocks point into it
            const auto blocks = Claude::RawElements(content);
            ASSERT_TRUE(blocks);
            ASSERT_EQ(blocks->size(), ids.size());
            for (size_t i = 0; i < ids.size(); ++i) {
                EXPECT_THAT(std::string((*blocks)[i]),
                    StartsWith(R"({"type":"tool_result","tool_use_id":")" + ids[i] + R"(")"));
            }
        };
        bench.claude->QueueToolUse("n0", "cart_add", R"({"text":"a"})");
        bench.claude->QueueText("It's in your cart.");
        EXPECT_EQ(bench.Say("Book a").text, "It's in your cart.");
        resultsAlone({"n0"});

        bench.claude->QueueResponse(WordsBeside("b", " \\n", {"cart_add"}));
        bench.claude->QueueText("It's there.");
        EXPECT_EQ(bench.Say("Book a").text, "It's there.");
        resultsAlone({"b0"});

        bench.claude->QueueResponse(WordsBeside("l", "Let me look.", {"things_find"}));
        bench.claude->QueueText("There are two.");
        EXPECT_EQ(bench.Say("How many?").text, "There are two.");
        resultsAlone({"l0"});

        bench.claude->QueueResponse(WordsBeside("m", "Let me look.", {"cart_add", "things_find"}));
        bench.claude->QueueText("There are two.");
        EXPECT_EQ(bench.Say("How many?").text, "There are two.");
        resultsAlone({"m0", "m1"});
        EXPECT_THAT(BodyStart(bench.LastRequest()), Not(HasSubstr(kNoteStart)));
    });
}

TEST(AssistantTurnRunnerTest, WhatWasSaidIsKeptWhenTheTurnCantFinish) {
    WithBench("TurnSaidThenStopped", [](TurnBench& bench) {
        bench.claude->QueueResponse(WordsBeside("t", "It opens at 9.", {"cart_add"}));
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        const TurnReply failed = bench.Say("When?");
        EXPECT_THAT(failed.text, StartsWith("It opens at 9.\n\nI can't answer right now."));
        EXPECT_THAT(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT display_text FROM assistant_messages WHERE id = $1", std::to_string(failed.messageId)),
            StartsWith("I can't answer right now.")) << "the words before it have a row of their own";

        bench.claude->QueueResponse(WordsBeside("u", "It opens at 9.", {"cart_add"}));
        bench.claude->QueueResponse(
            ResponseJson(R"([{"type":"text","text":"Bring a"}])", "max_tokens"));
        EXPECT_THAT(bench.Say("When?").text,
            StartsWith("It opens at 9.\n\nBring a\n\nI ran out of room"));
    });
}

TEST(AssistantTurnRunnerTest, APausedTurnGoesOn) {
    WithBench("TurnPaused", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"Searching"}])", "pause_turn"));
        bench.claude->QueueText("Found.");
        EXPECT_EQ(bench.Say("Hi").text, "Found.");
        EXPECT_EQ(bench.LastRequest().messages.back().role, Claude::Role::Assistant);
    });
}

TEST(AssistantTurnRunnerTest, EveryRequestSaysWhichStudioAndPersonWithoutNamingThem) {
    WithBench("TurnWho", [](TurnBench& bench) {
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        EXPECT_EQ(bench.LastRequest().userProfileId, "") << "none until the platform sets one";
        const std::string userId = bench.LastRequest().userId;
        EXPECT_EQ(userId, Aws::Sha256Hex("assistant-user:studio-one:" + std::to_string(bench.person.id)));

        bench.secrets->AddSecretTest(Secrets::kAssistantUserProfileId, "uprof_one");
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"a"})");
        bench.claude->QueueText("Found.");
        bench.Say("Find a");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u);
        for (size_t i = 1; i < requests.size(); ++i) {
            EXPECT_EQ(requests[i].userProfileId, "uprof_one");
            EXPECT_EQ(requests[i].userId, userId);
        }
    });
}

TEST(AssistantTurnRunnerTest, ATurnThatFailsBeforeAnythingIsAnsweredIsntCounted) {
    WithBench("TurnUncounted", [](TurnBench& bench) {
        bench.secrets->AddSecretTest(Secrets::kAssistantIncludedMessages, "2");
        const auto counted = [&bench] {
            return bench.txn.RunSqlStatementReturningOneValue(
                "SELECT (SELECT COALESCE(SUM(messages), 0) FROM assistant_usage_monthly) || ' ' || "
                "(SELECT COALESCE(SUM(messages), 0) FROM assistant_person_usage_daily)");
        };
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        EXPECT_EQ(bench.Say("Hi").messagesLeft, 2) << "it's still there to send";
        EXPECT_EQ(counted(), "0 0");
        bench.claude->QueueFailure(Claude::Failure::DeadlinePassed);
        bench.Say("Hi");
        EXPECT_EQ(counted(), "0 0");
        bench.claude->onSend = [] { throw std::runtime_error("something broke"); };
        EXPECT_THROW(bench.Say("Hi"), std::runtime_error);
        bench.claude->onSend = nullptr;
        EXPECT_EQ(counted(), "0 0");

        // A tool ran before it stopped, but the person still has no answer.
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"a"})");
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        EXPECT_EQ(bench.Say("Find a").messagesLeft, 2);
        EXPECT_EQ(counted(), "0 0");
        // Time ran out while the tool did.
        bench.claude->QueueToolUse("t2", "things_find", R"({"text":"a"})");
        bench.onTool = [&bench] { bench.now += kLongestTurn; };
        const TurnReply late = bench.Say("Find a");
        bench.onTool = nullptr;
        EXPECT_THAT(late.text, HasSubstr("took too long"));
        EXPECT_EQ(late.messagesLeft, 2);
        EXPECT_EQ(counted(), "0 0");
        // It stopped after a pause.
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"Searching"}])", "pause_turn"));
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        EXPECT_EQ(bench.Say("Hi").messagesLeft, 2);
        EXPECT_EQ(counted(), "0 0");
        // Something broke after a tool: not even the reply gets there.
        bench.claude->QueueToolUse("t3", "cart_add", R"({"text":"a"})");
        bench.onTool = [&bench] {
            bench.claude->onSend = [] { throw std::runtime_error("something broke"); };
        };
        EXPECT_THROW(bench.Say("Book a"), std::runtime_error);
        bench.onTool = nullptr;
        bench.claude->onSend = nullptr;
        EXPECT_EQ(counted(), "0 0");
    });
}

TEST(AssistantTurnRunnerTest, ATurnThatFailsAfterDoingSomethingInTheBrowserIsCounted) {
    WithBench("TurnDidSomething", [](TurnBench& bench) {
        bench.secrets->AddSecretTest(Secrets::kAssistantIncludedMessages, "2");
        bench.claude->QueueToolUse("t1", "cart_add", R"({"text":"a"})");
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        const TurnReply reply = bench.Say("Book a");
        EXPECT_EQ(reply.actions.size(), 1u) << "it's in their cart all the same";
        EXPECT_EQ(reply.messagesLeft, 1);
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT SUM(messages) FROM assistant_usage_monthly"), "1");
    });
}

TEST(AssistantTurnRunnerTest, AnExtraMessageThatFailsIsntCharged) {
    WithBench("TurnUncharged", [](TurnBench& bench) {
        bench.secrets->AddSecretTest(Secrets::kAssistantIncludedMessages, "1");
        bench.secrets->AddSecretTest(Secrets::kAssistantExtraMessagePriceCentsPerThousand, "100000");
        bench.secrets->AddSecretTest(Secrets::kAssistantExtraChargeLimitCents, "100");
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        for (int i = 0; i < 3; ++i) {
            bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
            EXPECT_THAT(bench.Say("Hi").text, HasSubstr("can't answer right now"));
            bench.claude->QueueToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
            bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
            EXPECT_THAT(bench.Say("Find a").text, HasSubstr("can't answer right now"));
        }
        EXPECT_THAT(bench.secrets->LookupSecretTest(Secrets::kAssistantExtraUsage),
            HasSubstr(R"("charge_millicents":0)"));
        bench.claude->QueueText("Hello.");
        EXPECT_EQ(bench.Say("Hi").text, "Hello.");
        EXPECT_THAT(bench.secrets->LookupSecretTest(Secrets::kAssistantExtraUsage),
            HasSubstr(R"("charge_millicents":100000)"));
        EXPECT_EQ(bench.Say("Hi").limit.limit, Limit::Allowance);
    });
}

// The chat limit and the ceiling.

const std::string kEmptyReply = ResponseJson("[]", "end_turn");

std::string Words(const std::string& words, int64_t promptTokens) {
    return ResponseJson(R"([{"type":"text","text":")" + words + R"("}])", "end_turn", promptTokens);
}

std::string Call(const std::string& id, const std::string& tool, const std::string& text, int64_t promptTokens) {
    return ResponseJson("[" + ToolUse(id, tool, R"({"text":")" + text + R"("})") + "]", "tool_use", promptTokens);
}

TEST(TurnLimitTest, TheCeilingIsUnderThePriceStepAndOverTheChatLimit) {
    EXPECT_EQ(kLongestConversationTokens, 95'000);
    EXPECT_LT(kLongestConversationTokens, kPromptCeilingTokens);
    // With room for the longest answer before the last request.
    EXPECT_LT(kPromptCeilingTokens + ReplyTokensFor(kPromptCeilingTokens), Claude::kLongPromptTokens);
}

TEST(TurnLimitTest, AReplyHasRoomForALongCallAndNeverReachesThePriceStep) {
    EXPECT_EQ(ReplyTokensFor(0), 8'000);
    EXPECT_EQ(ReplyTokensFor(70'000), 8'000) << "an admin's first message";
    EXPECT_EQ(ReplyTokensFor(94'000), 4'048);
    EXPECT_EQ(ReplyTokensFor(kPromptCeilingTokens), 2'048);
    EXPECT_EQ(ReplyTokensFor(kPromptCeilingTokens + 5'000), 2'048);
    for (int64_t prompt = 0; prompt <= kPromptCeilingTokens; prompt += 500) {
        EXPECT_LT(prompt + ReplyTokensFor(prompt), Claude::kLongPromptTokens) << prompt;
    }
}

TEST(TurnLimitTest, AReplyLateInALongChatIsAskedToBeShorter) {
    WithBench("ReplyRoom", [](TurnBench& bench) {
        bench.claude->QueueResponse(Call("t1", "things_find", "a", 94'000));
        bench.claude->QueueResponse(Words("Fine.", 94'100));
        bench.Say("A long chat");
        EXPECT_EQ(bench.claude->GetRequests().front().maxTokens, kMostReplyTokens);
        const int last = bench.LastRequest().maxTokens;
        EXPECT_LT(last, kMostReplyTokens);
        EXPECT_GE(last, kFewestReplyTokens);
    });
}

TEST(TurnLimitTest, AnAnswerThatPassesTheChatLimitKeepsItsToolsAndTheNextMessageStartsAgain) {
    WithBench("LimitPartway", [](TurnBench& bench) {
        bench.claude->QueueResponse(Words("Fine.", 80'000));
        EXPECT_FALSE(bench.Say("Under the limit").conversationOver);
        const int64_t first = bench.conversation;

        bench.claude->QueueResponse(Call("t1", "things_find", "a", kLongestConversationTokens + 1));
        bench.claude->QueueResponse(Call("t2", "cart_add", "a", kLongestConversationTokens + 100));
        bench.claude->QueueResponse(Words("It's in your cart.", kLongestConversationTokens + 200));
        const TurnReply reply = bench.Say("Past it");
        EXPECT_FALSE(reply.newConversation);
        EXPECT_EQ(reply.text, "It's in your cart.");
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find a", "cart_add a"));
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 4u);
        for (const Claude::MessagesRequest& request : requests) {
            EXPECT_EQ(request.toolChoice, Claude::ToolChoice::Auto);
        }
        EXPECT_TRUE(reply.conversationOver);
        EXPECT_EQ(bench.Status(), "capped");

        bench.claude->QueueText("Hello again.");
        const TurnReply next = bench.Say("Hello");
        EXPECT_TRUE(next.newConversation);
        EXPECT_NE(next.conversationId, first);
        EXPECT_EQ(bench.LastRequest().messages.size(), 2u) << "nothing is carried over";
    });
}

TEST(TurnLimitTest, NoRequestHasToolsOnceThePromptIsAtTheCeiling) {
    WithBench("LimitCeiling", [](TurnBench& bench) {
        bench.claude->QueueResponse(Call("t1", "things_find", "a", kPromptCeilingTokens - 1'000));
        // Its own words and its call count too: at the ceiling with the ten tokens of the answer.
        bench.claude->QueueResponse(Call("t2", "things_find", "b", kPromptCeilingTokens - 10));
        bench.claude->QueueResponse(Words("Two things.", kPromptCeilingTokens + 100));
        EXPECT_EQ(bench.Say("Look").text, "Two things.");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u);
        EXPECT_EQ(requests[1].toolChoice, Claude::ToolChoice::Auto);
        EXPECT_EQ(requests[2].toolChoice, Claude::ToolChoice::None);
        // There is no room left, but it's shorter than the words that would replace it.
        EXPECT_EQ(requests[2].messages.back().contentJson, UserContent({{"t2", R"({"found":"b"})", false}}, ""));
    });
}

TEST(TurnLimitTest, ARefusalIsSentWholeWhateverRoomIsLeft) {
    WithBench("LimitLongRefusal", [](TurnBench& bench) {
        bench.page.route = "booking";
        const std::string field(2'000, 'x');
        bench.claude->QueueResponse(ResponseJson("[" + ToolUse("t1", "page_fill_form",
            R"({"form":"booking_note","values":[{"field":")" + field + R"(","value":"a"}]})") + "]",
            "tool_use", kPromptCeilingTokens - 100));
        bench.claude->QueueText("I couldn't fill that in.");
        EXPECT_EQ(bench.Say("Fill it in").text, "I couldn't fill that in.");
        EXPECT_THAT(bench.LastContent(), HasSubstr("The form has no field " + field));
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr("too long to read")));
    });
}

TEST(TurnLimitTest, AResultThatWouldPassTheCeilingIsntSentAndASmallerOneCanBeAskedFor) {
    WithBench("LimitLongResult", [](TurnBench& bench) {
        const std::string longText(20'000, 'x');  // 10,000 tokens, counted at two bytes each
        bench.claude->QueueResponse(Call("t1", "things_find", longText, kPromptCeilingTokens - 5'000));
        bench.claude->QueueResponse(Call("t2", "things_find", "a", kPromptCeilingTokens - 4'000));
        bench.claude->QueueText("Found a.");
        EXPECT_EQ(bench.Say("Look").text, "Found a.");
        const std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u);
        EXPECT_THAT(requests[1].messages.back().contentJson, HasSubstr("too long to read"));
        EXPECT_THAT(requests[1].messages.back().contentJson, Not(HasSubstr("xxx")));
        EXPECT_EQ(requests[1].toolChoice, Claude::ToolChoice::Auto);
        EXPECT_THAT(requests[2].messages.back().contentJson, HasSubstr("found"));

        // Results in one step share the room, and one that fits is sent whole.
        const std::string half(6'000, 'y');
        bench.claude->QueueResponse(ResponseJson("[" + ToolUse("t3", "things_find", R"({"text":")" + half + R"("})")
            + "," + ToolUse("t4", "things_find", R"({"text":")" + half + R"("})") + "]",
            "tool_use", kPromptCeilingTokens - 5'000));
        bench.claude->QueueText("One of them.");
        bench.Say("Look at both");
        const std::string results = bench.LastContent();
        const auto blocks = Claude::RawElements(results);
        ASSERT_TRUE(blocks);
        ASSERT_EQ(blocks->size(), 2u);
        EXPECT_THAT(std::string((*blocks)[0]), HasSubstr(half));
        EXPECT_THAT(std::string((*blocks)[1]), HasSubstr("too long to read"));
    });
}

TEST(TurnLimitTest, AConfirmedCardsAnswerHasItsToolsAndItsLongResultIsKeptOutOfTheChat) {
    WithBench("LimitCard", [](TurnBench& bench) {
        bench.claude->QueueResponse(Call("t1", "thing_change", "a", kLongestConversationTokens + 1));
        const TurnReply asked = bench.Say("Change a");
        ASSERT_TRUE(asked.card);
        EXPECT_TRUE(asked.conversationOver);
        bench.claude->QueueResponse(Call("t2", "things_find", "a", kLongestConversationTokens + 200));
        bench.claude->QueueText("Changed, and here it is.");
        const TurnReply done = bench.Answer(asked.card->actionId, true);
        EXPECT_EQ(done.text, "Changed, and here it is.");
        EXPECT_THAT(bench.log->calls, Contains("things_find a"));

        const std::string longText(20'000, 'x');
        bench.claude->QueueResponse(Call("t3", "thing_change", longText, kPromptCeilingTokens - 5'000));
        const TurnReply longer = bench.Say("Change x");
        ASSERT_TRUE(longer.card);
        bench.claude->QueueText("Changed.");
        EXPECT_EQ(bench.Answer(longer.card->actionId, true).cardStatus, "done");
        EXPECT_THAT(bench.LastContent(), HasSubstr("This ran, but its result is too long to read"));
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr("xxx")));
        EXPECT_THAT(TableHelpers::AssistantActions(bench.db.GetDatabaseHelper())
                        .GetAction(bench.txn, longer.card->actionId)
                        .at(std::string(DbSchema::kAssistantActionsResultJson)),
            HasSubstr("xxx")) << "the record has all of it";
    });
}

TEST(TurnLimitTest, AMessageThereIsNoRoomForStartsAgain) {
    WithBench("LimitNoRoom", [](TurnBench& bench) {
        bench.claude->QueueResponse(Words("Fine.", kLongestConversationTokens));
        EXPECT_FALSE(bench.Say("At the limit").conversationOver);
        const int64_t first = bench.conversation;
        bench.claude->QueueText("Hello.");
        const TurnReply reply = bench.Say(std::string(2'000, 'a'));
        EXPECT_TRUE(reply.newConversation);
        EXPECT_NE(reply.conversationId, first);
        EXPECT_EQ(bench.LastRequest().messages.size(), 2u);
        EXPECT_EQ(bench.LastRequest().toolChoice, Claude::ToolChoice::Auto);
        bench.conversation = first;
        EXPECT_EQ(bench.Status(), "capped");
    });
}

TEST(TurnLimitTest, AMessageStartsAgainWhenAnOrdinaryResultWouldntFit) {
    WithBench("LimitLookupRoom", [](TurnBench& bench) {
        const std::string openings(13'000, 'x');  // what a real answer's lookups came to
        // Room for the words, but not for what they need looked up.
        bench.claude->QueueResponse(Words("Fine.", 94'500));
        EXPECT_FALSE(bench.Say("Hi").conversationOver);
        const int64_t first = bench.conversation;
        bench.claude->QueueResponse(Call("t1", "things_find", openings, 60'000));
        bench.claude->QueueResponse(Words("At 9.", 65'000));
        const TurnReply reply = bench.Say("When is yoga on Saturday?");
        EXPECT_TRUE(reply.newConversation);
        EXPECT_NE(reply.conversationId, first);
        EXPECT_THAT(bench.LastContent(), HasSubstr(openings));

        // The fullest chat that goes on has room for it.
        bench.claude->QueueResponse(Words("Fine.", 87'500));
        bench.Say("Thanks");
        bench.claude->QueueResponse(Call("t2", "things_find", openings, 87'900));
        bench.claude->QueueResponse(Words("At 10.", 93'000));
        const TurnReply next = bench.Say("And on Sunday?");
        EXPECT_FALSE(next.newConversation);
        EXPECT_THAT(bench.LastContent(), HasSubstr(openings));
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr("too long to read")));
    });
}

// Words that are never thrown away.

// The good answer, and a page_open that forgot which booking.
std::string RefusedPage(const std::string& id, const std::string& words) {
    return ResponseJson(R"([{"type":"text","text":")" + words + R"("},)"
        + ToolUse(id, "page_open", R"({"route":"booking","params":[]})") + "]", "tool_use");
}

TEST(TurnWordsTest, WordsBesideARefusedPageAreTheAnswerOnce) {
    WithBench("WordsRefusedPage", [](TurnBench& bench) {
        const std::string words = "Yes, Caleb has openings Thu Dec 31 at 11:00 AM.";
        bench.claude->QueueResponse(RefusedPage("t1", words));
        bench.claude->QueueResponse(kEmptyReply);
        const TurnReply reply = bench.Say("You can't look up his availability?");
        EXPECT_EQ(reply.text, words);
        EXPECT_THAT(reply.actions, IsEmpty());
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT display_text FROM assistant_messages WHERE id = $1", std::to_string(reply.messageId)), words);
        EXPECT_EQ(bench.claude->GetRequests().size(), 2u) << "it has its answer: nothing more to ask for";
        const std::string results = bench.LastContent();
        EXPECT_THAT(results, HasSubstr("Call things_find to get it"));
        EXPECT_THAT(results, HasSubstr("already part of your reply"));
        EXPECT_THAT(results, HasSubstr("One of these calls did nothing"));

        // It opens the page after all, writing the same again beside it and after.
        bench.claude->QueueResponse(RefusedPage("t2", words));
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":")" + words + R"("},)"
            + ToolUse("t3", "page_open", R"({"route":"booking","params":[{"name":"id","value":"7"}]})") + "]",
            "tool_use"));
        bench.claude->QueueText(words);
        const TurnReply again = bench.Say("And now?");
        EXPECT_EQ(again.text, words);
        EXPECT_EQ(again.actions.size(), 1u);
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr("One of these calls did nothing")));

        // What is new still comes after.
        bench.claude->QueueResponse(RefusedPage("t4", words));
        bench.claude->QueueText("Which day?");
        EXPECT_EQ(bench.Say("Hm").text, words + "\n\nWhich day?");
    });
}

TEST(TurnWordsTest, OnlyTheLastPartWrittenAgainIsShownOnce) {
    WithBench("WordsLastPartAgain", [](TurnBench& bench) {
        bench.claude->QueueResponse(RefusedPage("t1", "It opens at 9."));
        bench.claude->QueueResponse(RefusedPage("t2", "Bring a mat."));
        bench.claude->QueueText("Bring a mat.");
        EXPECT_EQ(bench.Say("When?").text, "It opens at 9.\n\nBring a mat.");
        // The end of a part isn't the part: this one is new.
        bench.claude->QueueResponse(RefusedPage("t3", "It opens at 9."));
        bench.claude->QueueText("at 9.");
        EXPECT_EQ(bench.Say("When?").text, "It opens at 9.\n\nat 9.");
    });
}

TEST(TurnWordsTest, AnEmptyReplyAfterALookupGetsASecondTryWhateverWasSaidBefore) {
    WithBench("WordsLookupSince", [](TurnBench& bench) {
        const LogCapture log;
        const std::string before = "Let me open Caleb's page.";
        bench.claude->QueueResponse(RefusedPage("t1", before));
        bench.claude->QueueToolUse("t2", "things_find", R"({"text":"a"})");
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("He has openings on Thursday.");
        EXPECT_EQ(bench.Say("Can you show me Caleb's availability?").text,
            before + "\n\nHe has openings on Thursday.");
        EXPECT_EQ(bench.LastRequest().toolChoice, Claude::ToolChoice::None);
        EXPECT_THAT(bench.LastContent(), HasSubstr("only what you wrote before your last tool calls"));
        EXPECT_EQ(log.Count("event=no_words"), 0);

        // Empty twice: the person hears that it went wrong, and the log counts it.
        bench.claude->QueueResponse(RefusedPage("t3", before));
        bench.claude->QueueToolUse("t4", "things_find", R"({"text":"a"})");
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueResponse(kEmptyReply);
        const TurnReply nothing = bench.Say("And now?");
        EXPECT_THAT(nothing.text, StartsWith(before + "\n\nSomething went wrong"));
        EXPECT_EQ(log.Count("event=no_words"), 1);

        // Words after the lookup are its answer: nothing more to ask for.
        const size_t sent = bench.claude->GetRequests().size();
        bench.claude->QueueResponse(RefusedPage("t5", before));
        bench.claude->QueueToolUse("t6", "things_find", R"({"text":"a"})");
        bench.claude->QueueResponse(RefusedPage("t7", "Thursday is open."));
        bench.claude->QueueResponse(kEmptyReply);
        EXPECT_EQ(bench.Say("Which day?").text, before + "\n\nThursday is open.");
        EXPECT_EQ(bench.claude->GetRequests().size(), sent + 4);
    });
}

TEST(TurnWordsTest, WordsWrittenAgainAreOneMessageWhenTheChatIsLoadedAgain) {
    WithBench("WordsStoredOnce", [](TurnBench& bench) {
        const std::string words = "Yes, Caleb has openings.";
        // The assistant's messages as loading the chat lists them: every row with text.
        const auto listed = [&bench] {
            return bench.txn.RunSqlStatementReturningOneValue(
                "SELECT string_agg(display_text, '|' ORDER BY position) FROM assistant_messages "
                "WHERE role = 'assistant' AND display_text <> '' AND conversation_id = $1",
                std::to_string(bench.conversation));
        };
        const auto textOf = [&bench](int64_t messageId) {
            return bench.txn.RunSqlStatementReturningOneValue(
                "SELECT display_text FROM assistant_messages WHERE id = $1", std::to_string(messageId));
        };
        bench.claude->QueueResponse(RefusedPage("t1", words));
        bench.claude->QueueText(words);
        const TurnReply reply = bench.Say("Is Caleb free?");
        EXPECT_EQ(reply.text, words);
        EXPECT_EQ(listed(), words);
        EXPECT_EQ(textOf(reply.messageId), words) << "a thumb goes to the words";

        // Beside a second page and a lookup too, and beside a card.
        bench.claude->QueueResponse(RefusedPage("t2", "Which day?"));
        bench.claude->QueueResponse(RefusedPage("t3", "Which day?"));
        bench.claude->QueueResponse(WordsBeside("t4", "Which day?", {"things_find"}));
        bench.claude->QueueResponse(WordsBeside("t5", "Which day?", {"thing_change"}));
        const TurnReply card = bench.Say("Book it");
        ASSERT_TRUE(card.card);
        EXPECT_EQ(card.text, "Which day?");
        EXPECT_EQ(listed(), words + "|Which day?");
        EXPECT_EQ(textOf(card.messageId), "Which day?");
        EXPECT_THAT(BodyStart(bench.LastRequest()), HasSubstr("Which day?")) << "the model still has them";
    });
}

TEST(TurnWordsTest, WordsBesideAPageThatWasNeverTriedAreKeptToo) {
    WithBench("WordsSkippedPage", [](TurnBench& bench) {
        std::string calls = "[";
        for (int i = 1; i < kMostToolCalls; ++i) {
            calls += (i > 1 ? "," : "") + ToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        // The last call of the turn's twelve is a page, and one more is past them.
        bench.claude->QueueResponse(ResponseJson(calls + "]", "tool_use"));
        const std::string home = R"({"route":"home","params":[]})";
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"It opens at 9."},)"
            + ToolUse("p1", "page_open", home) + "," + ToolUse("p2", "page_open", home) + "]", "tool_use"));
        bench.claude->QueueResponse(kEmptyReply);
        const TurnReply reply = bench.Say("When?");
        EXPECT_EQ(reply.text, "It opens at 9.");
        EXPECT_EQ(reply.actions.size(), 1u);
        EXPECT_THAT(bench.LastContent(), HasSubstr("Too many tool calls"));
    });
}

TEST(TurnWordsTest, WordsBesideARefusedCartArentTheAnswer) {
    WithBench("WordsRefusedCart", [](TurnBench& bench) {
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"It's in your cart."},)"
            + ToolUse("t1", "cart_add", R"({"wrong":"a"})") + "]", "tool_use"));
        bench.claude->QueueText("I couldn't add it.");
        EXPECT_EQ(bench.Say("Book a").text, "I couldn't add it.");
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr(kNoteStart)));
    });
}

TEST(TurnWordsTest, AnEmptyReplyGetsASecondTryAlsoWhenTheToolsAreGone) {
    WithBench("WordsSecondTry", [](TurnBench& bench) {
        // At the ceiling.
        bench.claude->QueueResponse(Call("t1", "things_find", "a", kPromptCeilingTokens));
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("There is one.");
        EXPECT_EQ(bench.Say("How many?").text, "There is one.");
        std::vector<Claude::MessagesRequest> requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u);
        EXPECT_EQ(requests[1].toolChoice, Claude::ToolChoice::None);
        EXPECT_THAT(bench.LastContent(), HasSubstr("in words"));

        // On the last call a message gets.
        for (int i = 1; i < kMostModelCalls; ++i) {
            bench.claude->QueueToolUse("u" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("Still one.");
        EXPECT_EQ(bench.Say("Are you sure?").text, "Still one.");
        requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u + kMostModelCalls + 1u);
        EXPECT_EQ(requests.back().toolChoice, Claude::ToolChoice::None);
    });
}

TEST(TurnWordsTest, AnEmptyReplyBeforeAnyToolGetsASecondTryTheApiTakes) {
    WithBench("WordsFirstReplyEmpty", [](TurnBench& bench) {
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("Hello.");
        const TurnReply reply = bench.Say("Hi");
        EXPECT_EQ(reply.text, "Hello.");
        const std::vector<Claude::Message> messages = bench.LastRequest().messages;
        ASSERT_EQ(messages.size(), 4u);
        EXPECT_EQ(messages[1].role, Claude::Role::System);
        EXPECT_EQ(messages[2].role, Claude::Role::Assistant) << "no user message straight after a system one";
        EXPECT_EQ(messages[3].role, Claude::Role::User);
        EXPECT_THAT(messages[3].contentJson, HasSubstr(kNoteStart));
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM assistant_messages WHERE display_text <> ''"), "2") << "nobody sees the rest";

        // After a pause the last message is Claude's own.
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"Searching"}])", "pause_turn"));
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("Found.");
        EXPECT_EQ(bench.Say("Find it").text, "Found.");
        const std::vector<Claude::Message> paused = bench.LastRequest().messages;
        EXPECT_EQ(paused.back().role, Claude::Role::User);
        EXPECT_THAT(paused[paused.size() - 2].contentJson, HasSubstr("Searching"));
    });
}

TEST(TurnWordsTest, TwoEmptyRepliesSaySomethingWentWrongAndTheLogCountsThem) {
    WithBench("WordsTwiceEmpty", [](TurnBench& bench) {
        const LogCapture log;
        const auto emptyTwice = [&bench] {
            bench.claude->QueueResponse(kEmptyReply);
            bench.claude->QueueResponse(kEmptyReply);
        };
        const auto saysSo = [](const TurnReply& reply) {
            EXPECT_THAT(reply.text, HasSubstr("omething went wrong"));
            EXPECT_THAT(reply.text, HasSubstr("another try"));
            EXPECT_THAT(reply.text, Not(HasSubstr("don't have an answer")));
        };
        const std::string line = "event=no_words conversation=" + std::to_string(bench.conversation);
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"a"})");
        emptyTwice();
        const TurnReply nothing = bench.Say("Can you show me Caleb's availability?");
        saysSo(nothing);
        EXPECT_THAT(nothing.text, Not(HasSubstr("That worked")));
        EXPECT_EQ(bench.claude->GetRequests().size(), 3u) << "one second try, and no third";
        EXPECT_EQ(log.Count(line), 1);

        bench.claude->QueueToolUse("t2", "cart_add", R"({"text":"a"})");
        emptyTwice();
        const TurnReply did = bench.Say("Book a");
        saysSo(did);
        EXPECT_THAT(did.text, StartsWith("That worked")) << "or they'd ask for it twice";
        EXPECT_EQ(log.Count(line), 2);

        TurnReply card = bench.Card("a");
        emptyTwice();
        const TurnReply changed = bench.Answer(card.card->actionId, true);
        saysSo(changed);
        EXPECT_THAT(changed.text, StartsWith("That worked"));
        card = bench.Card("b");
        emptyTwice();
        const TurnReply cancelled = bench.Answer(card.card->actionId, false);
        saysSo(cancelled);
        EXPECT_THAT(cancelled.text, Not(HasSubstr("That worked")));
        EXPECT_EQ(log.Count(line), 4);

        bench.claude->QueueText("Yes.");
        bench.Say("Are you there?");
        EXPECT_EQ(log.Count("event=no_words"), 4) << "only when the line is shown";
    });
}

// How a chat went wrong.

TEST(ChatTroubleTest, AChatThatWentWellRecordsNothing) {
    WithBench("TroubleNone", [](TurnBench& bench) {
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"a"})");
        bench.claude->QueueText("Yoga is at 9 on Saturday.");
        bench.Say("When is yoga on Saturday?");
        bench.claude->QueueText("At 10.");
        bench.Say("And when is yoga on Sunday?");
        const TurnReply asked = bench.Card("a");
        bench.claude->QueueText("Changed.");
        bench.Answer(asked.card->actionId, true);
        // An empty reply that got its words the second time went well.
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("You're welcome.");
        bench.Say("Thanks");
        // A refusal is the helpdesk doing its job.
        bench.claude->QueueResponse(ResponseJson("[]", "refusal"));
        bench.Say("something awful");
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM assistant_conversation_troubles"), "0");
    });
}

TEST(ChatTroubleTest, TheLastResortMessageIsRecordedOnceHoweverOftenItIsShown) {
    WithBench("TroubleNoWords", [](TurnBench& bench) {
        for (const char* words : {"Hello there", "What's on today?"}) {
            bench.claude->QueueResponse(kEmptyReply);
            bench.claude->QueueResponse(kEmptyReply);
            EXPECT_THAT(bench.Say(words).text, HasSubstr("omething went wrong"));
        }
        EXPECT_THAT(bench.Troubles(), ElementsAre("no_words"));
    });
}

TEST(ChatTroubleTest, AnAnswerWhoseToolsWereTakenAwayIsRecorded) {
    WithBench("TroubleLostTools", [](TurnBench& bench) {
        bench.claude->QueueResponse(Call("t1", "things_find", "a", kPromptCeilingTokens - 1'000));
        bench.claude->QueueResponse(Call("t2", "things_find", "b", kPromptCeilingTokens - 10));
        bench.claude->QueueResponse(Words("One thing.", kPromptCeilingTokens + 100));
        EXPECT_EQ(bench.Say("Look").text, "One thing.");
        EXPECT_THAT(bench.Troubles(), ElementsAre("lost_tools"));

        // Past the chat limit with its tools is no trouble, and it still wants a
        // tool after they're gone is the same one.
        bench.claude->QueueResponse(Call("t3", "things_find", "a", kLongestConversationTokens + 1));
        bench.claude->QueueResponse(Words("Here.", kLongestConversationTokens + 100));
        bench.Say("Look elsewhere");
        EXPECT_THAT(bench.Troubles(), IsEmpty());
        bench.claude->QueueResponse(Call("t4", "things_find", "a", kPromptCeilingTokens - 10));
        bench.claude->QueueResponse(Call("t5", "things_find", "b", kPromptCeilingTokens + 10));
        EXPECT_THAT(bench.Say("Look in a third place").text, HasSubstr("more steps"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("lost_tools"));
    });
}

TEST(ChatTroubleTest, AnAnswerThatRanOutOfStepsIsRecorded) {
    WithBench("TroubleSteps", [](TurnBench& bench) {
        for (int i = 1; i <= 8; ++i) {
            bench.claude->QueueToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        EXPECT_THAT(bench.Say("Look again and again").text, HasSubstr("more steps"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_steps"));

        // Also when it answers with what it has after its twelfth tool call.
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        std::string calls = "[";
        for (int i = 1; i <= 13; ++i) {
            calls += (i > 1 ? "," : "") + ToolUse("u" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        bench.claude->QueueResponse(ResponseJson(calls + "]", "tool_use"));
        bench.claude->QueueText("Here's what I have.");
        bench.Say("Everything");
        EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_steps"));
    });
}

// Well before the caps, with none of them reached.
TEST(ChatTroubleTest, AnAnswerThatStopsForMoreStepsItCantHaveIsRecorded) {
    WithBench("TroubleStepsEarly", [](TurnBench& bench) {
        const auto stops = [&bench](const char* what) {
            EXPECT_THAT(bench.Say(what).text, HasSubstr("more steps")) << what;
            EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_steps")) << what;
            bench.conversation = bench.Runner().StartConversation(bench.txn);
        };
        bench.claude->QueueResponse(ResponseJson("[]", "pause_turn"));
        stops("Paused with nothing");
        bench.claude->QueueResponse(ResponseJson("[]", "tool_use"));
        stops("Wants a tool without naming one");
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"a"})");
        stops("Asked for words and wants a tool");
    });
}

// Its tools weren't taken away for the ceiling, so stopping is what went wrong.
TEST(ChatTroubleTest, ASecondTryForWordsThatStopsAtTheCeilingIsRecorded) {
    WithBench("TroubleSecondTryStops", [](TurnBench& bench) {
        const std::string empty = ResponseJson("[]", "end_turn", kPromptCeilingTokens - 1);
        for (const std::string& stop : {Call("t1", "things_find", "a", kPromptCeilingTokens + 10),
                 ResponseJson("[]", "pause_turn", kPromptCeilingTokens + 10)}) {
            bench.claude->QueueResponse(empty);
            bench.claude->QueueResponse(stop);
            EXPECT_THAT(bench.Say("Look").text, HasSubstr("more steps")) << stop;
            EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_steps")) << stop;
            bench.conversation = bench.Runner().StartConversation(bench.txn);
        }

        // With its tools gone before the second try, that is what went wrong.
        bench.claude->QueueResponse(Call("t2", "things_find", "a", kPromptCeilingTokens - 10));
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn", kPromptCeilingTokens + 10));
        bench.claude->QueueResponse(Call("t3", "things_find", "b", kPromptCeilingTokens + 20));
        EXPECT_THAT(bench.Say("Look elsewhere").text, HasSubstr("more steps"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("lost_tools"));
    });
}

// The second try has no tools whatever is left, so that it's the last step, or
// that the ceiling is reached by then, took nothing away.
TEST(ChatTroubleTest, ASecondTryForWordsThatGetsThemRecordsNothing) {
    WithBench("TroubleSecondTry", [](TurnBench& bench) {
        for (int i = 1; i <= 6; ++i) {
            bench.claude->QueueToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        bench.claude->QueueResponse(kEmptyReply);
        bench.claude->QueueText("Here it is.");
        EXPECT_EQ(bench.Say("Look around").text, "Here it is.");
        EXPECT_EQ(bench.claude->GetRequests().size(), static_cast<size_t>(kMostModelCalls));
        EXPECT_THAT(bench.Troubles(), IsEmpty());

        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn", kPromptCeilingTokens - 1));
        bench.claude->QueueText("Hello.");
        EXPECT_EQ(bench.Say("Hi").text, "Hello.");
        EXPECT_EQ(bench.LastRequest().toolChoice, Claude::ToolChoice::None);
        EXPECT_THAT(bench.Troubles(), IsEmpty());
    });
}

TEST(ChatTroubleTest, AnAnswerThatRanOutOfTimeIsRecordedAndAnOutageIsnt) {
    WithBench("TroubleTime", [](TurnBench& bench) {
        bench.onTool = [&] { bench.now += std::chrono::seconds(24); };
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"a"})");
        EXPECT_THAT(bench.Say("Slow").text, HasSubstr("took too long"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_time"));

        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueFailure(Claude::Failure::DeadlinePassed);
        EXPECT_THAT(bench.Say("Slower").text, HasSubstr("took too long"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_time"));

        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueFailure(Claude::Failure::ConnectionFailed);
        EXPECT_THAT(bench.Say("Anyone there").text, HasSubstr("can't answer right now"));
        EXPECT_THAT(bench.Troubles(), IsEmpty());

        // One that used up the time is what the person was told: it took too long.
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->onSend = [&] { bench.now += std::chrono::seconds(24); };
        bench.claude->QueueFailure(Claude::Failure::ConnectionFailed);
        EXPECT_THAT(bench.Say("Still nobody").text, HasSubstr("took too long"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("out_of_time"));
    });
}

TEST(ChatTroubleTest, AnAnswerLongerThanAReplyMayBeIsRecordedAlsoAfterACard) {
    WithBench("TroubleTooLong", [](TurnBench& bench) {
        const TurnReply asked = bench.Card("a");
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"First,"}])", "max_tokens"));
        EXPECT_THAT(bench.Answer(asked.card->actionId, true).text, HasSubstr("ran out of room"));
        EXPECT_THAT(bench.Troubles(), ElementsAre("too_long"));
    });
}

// The three chats that this was made for began so.
TEST(ChatTroubleTest, TheSameQuestionAgainInOneChatIsRecorded) {
    WithBench("TroubleAskedAgain", [](TurnBench& bench) {
        bench.claude->QueueText("I can't say.");
        bench.Say("Can you show me Caleb's massage availability?");
        EXPECT_THAT(bench.Troubles(), IsEmpty());
        bench.claude->QueueText("I still can't say.");
        bench.Say("Caleb is a massage therapist. You can't look up his availability?");
        EXPECT_THAT(bench.Troubles(), ElementsAre("asked_again"));
        bench.claude->QueueText("No.");
        bench.Say("Can you show me Caleb's massage availability?");
        EXPECT_THAT(bench.Troubles(), ElementsAre("asked_again"));
    });
}

TEST(ChatTroubleTest, ANewChatThatStartsWithTheSameQuestionIsRecordedOnTheLastOne) {
    WithBench("TroubleNewChat", [](TurnBench& bench) {
        const std::string question = "When is yoga on Saturday?";
        const int64_t first = bench.conversation;
        bench.claude->QueueText("I can't say.");
        bench.Say(question);
        const int64_t second = bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("I can't say.");
        bench.Say(question);
        EXPECT_THAT(bench.Troubles(first), ElementsAre("asked_again"));
        EXPECT_THAT(bench.Troubles(second), IsEmpty()) << "its own answer may do";

        // Only the last answer that didn't do; and a chat's later words are its own.
        const int64_t third = bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        bench.claude->QueueText("At 9.");
        bench.Say(question);
        EXPECT_THAT(bench.Troubles(second), IsEmpty());
        EXPECT_THAT(bench.Troubles(third), IsEmpty());
        const int64_t fourth = bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("At 9.");
        bench.Say(question);
        EXPECT_THAT(bench.Troubles(third), ElementsAre("asked_again"));
        EXPECT_THAT(bench.Troubles(second), IsEmpty());
        EXPECT_THAT(bench.Troubles(fourth), IsEmpty());
    });
}

TEST(ChatTroubleTest, LongAfterOrFromSomeoneElseItsANewQuestion) {
    WithBench("TroubleLater", [](TurnBench& bench) {
        const std::string question = "What classes are there today?";
        const auto age = [&bench](int64_t us) {
            bench.txn.RunSqlStatement("UPDATE assistant_messages SET created_us = now_us() - $1::bigint",
                std::to_string(us));
        };
        const auto rows = [&bench] {
            return bench.txn.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM assistant_conversation_troubles");
        };
        bench.claude->QueueText("Yoga.");
        bench.Say(question);
        age(kAskedAgainWithinUs + 1'000'000);
        bench.claude->QueueText("Yoga.");
        bench.Say(question);
        EXPECT_EQ(rows(), "0");

        const int64_t first = bench.person.id;
        const int64_t firsts = bench.conversation;
        bench.person.id = bench.db.AddPerson(bench.txn, "other@example.com", "Bo", "Test", "h");
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("Yoga.");
        bench.Say(question);
        EXPECT_EQ(rows(), "0");

        bench.person.id = first;
        age(kAskedAgainWithinUs - 60'000'000);
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("Yoga.");
        bench.Say(question);
        EXPECT_THAT(bench.Troubles(firsts), ElementsAre("asked_again"));
        EXPECT_EQ(rows(), "1");
    });
}

TEST(ChatTroubleTest, AMessagePastALimitRecordsNothing) {
    WithBench("TroubleLimited", [](TurnBench& bench) {
        bench.secrets->AddSecret(bench.txn, Secrets::kAssistantDailyMessagesMember, "1");
        bench.claude->QueueText("I can't say.");
        bench.Say("When is yoga on Saturday?");
        EXPECT_EQ(bench.Say("When is yoga on Saturday?").outcome, TurnReply::Outcome::Limited);
        EXPECT_THAT(bench.Troubles(), IsEmpty());
    });
}

// Tool search.

// ---- The second look (7.7) ----

void TurnOnSecondLook(TurnBench& bench) {
    bench.secrets->AddSecretTest(Secrets::kAssistantSecondLook, "true");
}

// What the chat shows when it's loaded again: the words of the model's messages.
std::string Shown(TurnBench& bench) {
    std::string shown;
    for (const KeyValueTable& row : TableHelpers::AssistantMessages(bench.db.GetDatabaseHelper())
             .GetMessages(bench.txn, bench.conversation)) {
        const std::string& text = row.at(std::string(DbSchema::kAssistantMessagesDisplayText));
        if (row.at(std::string(DbSchema::kAssistantMessagesRole)) == "assistant" && !text.empty()) {
            shown += "[" + text + "]";
        }
    }
    return shown;
}

TEST(SecondLookTurnTest, ItIsOffUntilThePlatformTurnsItOn) {
    WithBench("SecondLookOff", [](TurnBench& bench) {
        bench.claude->QueueText("We open at 9.");
        EXPECT_EQ(bench.Say("When?").text, "We open at 9.");
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
    });
}

TEST(SecondLookTurnTest, AnAnswerThatHoldsIsShownAsItWas) {
    WithBench("SecondLookHolds", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        bench.claude->QueueText("One mat.");
        bench.claude->QueueText("NONE");
        EXPECT_EQ(bench.Say("Any mats?").text, "One mat.");
        EXPECT_EQ(Shown(bench), "[One mat.]");
        const Claude::MessagesRequest look = bench.LastRequest();
        EXPECT_TRUE(look.toolsJson.empty());
        ASSERT_EQ(look.messages.size(), 1u);
        for (const char* part : {"Any mats?", "things_find", "It returned: ", "One mat."}) {
            EXPECT_THAT(look.messages[0].contentJson, HasSubstr(part));
        }
        EXPECT_THAT(look.system.at(1).text, HasSubstr("The studio opens at 9."));
        // The next turn's history doesn't have it.
        bench.claude->QueueText("Bye.");
        bench.claude->QueueText("NONE");
        bench.Say("Bye");
        const auto requests = bench.claude->GetRequests();
        EXPECT_THAT(BodyStart(requests[3]), StartsWith(BodyStart(requests[1])));
        EXPECT_THAT(BodyStart(requests[3]), Not(HasSubstr("NONE")));
    });
}

TEST(SecondLookTurnTest, AnAnswerThatDoesntHoldIsWrittenAgainAndMayLookThingsUp) {
    WithBench("SecondLookFinds", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.claude->QueueText("There are no mats.");
        bench.claude->QueueText("\"no mats\" | nobody looked | WRONG");
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        bench.claude->QueueText("There is one mat.");
        const TurnReply reply = bench.Say("Any mats?");
        EXPECT_EQ(reply.text, "There is one mat.");
        EXPECT_EQ(Shown(bench), "[There is one mat.]") << "also when the chat is loaded again";
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find mat"));
        EXPECT_THAT(bench.Troubles(), IsEmpty());
        const auto requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 4u) << "one second look in a turn";
        EXPECT_THAT(requests[2].messages.back().contentJson, HasSubstr("nobody looked"));
        EXPECT_THAT(BodyStart(requests[2]), StartsWith(BodyStart(requests[0])));
    });
}

TEST(SecondLookTurnTest, WordsSaidWhileActingAreCheckedAndReplacedToo) {
    WithBench("SecondLookSaid", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.claude->QueueResponse(WordsBeside("t", "It costs 5 dollars.", {"cart_add"}));
        bench.claude->QueueText("It's in your cart.");
        bench.claude->QueueText("\"5 dollars\" | it's 6 | WRONG");
        bench.claude->QueueText("It costs 6 dollars, and it's in your cart.");
        const TurnReply reply = bench.Say("Book it");
        EXPECT_EQ(reply.text, "It costs 6 dollars, and it's in your cart.");
        EXPECT_EQ(reply.actions.size(), 1u);
        EXPECT_EQ(Shown(bench), "[It costs 6 dollars, and it's in your cart.]");
    });
}

TEST(SecondLookTurnTest, WordsThatDontHoldAreLeftOutBesideACard) {
    WithBench("SecondLookCard", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.claude->QueueResponse(WordsBeside("t", "Everyone gets an email.", {"thing_change"}));
        bench.claude->QueueText("\"Everyone\" | the card says nobody | WRONG");
        const TurnReply reply = bench.Say("Change a");
        ASSERT_TRUE(reply.card);
        EXPECT_EQ(reply.text, "");
        EXPECT_NE(reply.messageId, 0);
        EXPECT_EQ(Shown(bench), "");
        EXPECT_THAT(bench.LastContent(), HasSubstr("Change a")) << "it was given the card";

        // Confirmed, the turn goes on from what the model wrote.
        bench.claude->QueueText("Done, it's changed.");
        bench.claude->QueueText("NONE");
        EXPECT_EQ(bench.Answer(reply.card->actionId, true).text, "Done, it's changed.");

        bench.claude->QueueResponse(WordsBeside("u", "Nobody is emailed.", {"thing_change"}));
        bench.claude->QueueText("NONE");
        EXPECT_EQ(bench.Say("Change a").text, "Nobody is emailed.");
    });
}

TEST(SecondLookTurnTest, ACardWithoutWordsIsntChecked) {
    WithBench("SecondLookBareCard", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.Card("a");
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
    });
}

TEST(SecondLookTurnTest, TheAnswerStandsWhenTheLookFails) {
    WithBench("SecondLookFails", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.claude->QueueText("One mat.");
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        EXPECT_EQ(bench.Say("Any mats?").text, "One mat.");
        EXPECT_EQ(Shown(bench), "[One mat.]");
    });
}

TEST(SecondLookTurnTest, TheFirstAnswerIsShownWhenThereIsNoOther) {
    WithBench("SecondLookNoOther", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        const auto start = [&] {
            bench.claude->QueueText("One mat.");
            bench.claude->QueueText("\"One\" | it's two | WRONG");
        };
        start();
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        const TurnReply failed = bench.Say("Any mats?");
        EXPECT_EQ(failed.text, "One mat.");
        EXPECT_EQ(Shown(bench), "[One mat.]");

        start();
        bench.claude->QueueResponse(ResponseJson("[]", "end_turn"));
        EXPECT_EQ(bench.Say("And blocks?").text, "One mat.");

        start();
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"Well"}])", "max_tokens"));
        EXPECT_EQ(bench.Say("And ropes?").text, "One mat.");
        EXPECT_THAT(bench.Troubles(), IsEmpty()) << "the person got an answer";
        bench.claude->QueueText("Hello.");
        bench.claude->QueueText("NONE");
        EXPECT_EQ(bench.Say("Hi").text, "Hello.");
    });
}

TEST(SecondLookTurnTest, WithoutTimeToWriteItAgainNobodyLooks) {
    WithBench("SecondLookLate", [](TurnBench& bench) {
        TurnOnSecondLook(bench);
        bench.onTool = [&] { bench.now += kLongestTurn - kLongestSecondLook - kTimeToPutRight; };
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        bench.claude->QueueText("One mat.");
        EXPECT_EQ(bench.Say("Any mats?").text, "One mat.");
        EXPECT_EQ(bench.claude->GetRequests().size(), 2u);
    });
}

TEST(SecondLookTurnTest, WhatItCostsIsCounted) {
    WithBench("SecondLookCost", [](TurnBench& bench) {
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        const int64_t without = std::stoll(bench.Field(DbSchema::kAssistantConversationsCostMicros));
        TurnOnSecondLook(bench);
        bench.claude->QueueText("Hello.");
        bench.claude->QueueText("NONE");
        bench.Say("Hi there");
        EXPECT_EQ(std::stoll(bench.Field(DbSchema::kAssistantConversationsCostMicros)), 3 * without);
    });
}

TEST(AssistantTurnRunnerTest, WithNothingDeferredTheRequestsToolsAreWhatTheyAlwaysWere) {
    WithBench("TurnNothingDeferred", [](TurnBench& bench) {
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        const Claude::MessagesRequest before = bench.LastRequest();

        // A size the person's tools don't pass, and a list: nothing changes, the
        // conversation and its cached prefix included.
        bench.loading.alwaysLoaded = {"things_find"};
        bench.loading.deferOver = 50;
        bench.claude->QueueText("Hello again.");
        const TurnReply reply = bench.Say("Hi again");
        const Claude::MessagesRequest after = bench.LastRequest();

        EXPECT_FALSE(reply.newConversation);
        EXPECT_EQ(after.toolsJson, before.toolsJson);
        EXPECT_THAT(after.toolsJson, Not(HasSubstr("defer_loading")));
        EXPECT_THAT(after.toolsJson, Not(HasSubstr("tool_search")));
        // The request of before is the start of the one after, byte for byte.
        EXPECT_THAT(BodyStart(after), StartsWith(BodyStart(before)));
    });
}

TEST(AssistantTurnRunnerTest, ALargeSetGoesOutDeferredButForTheToolsTheAppKeepsLoaded) {
    WithBench("TurnDeferred", [](TurnBench& bench) {
        bench.loading.alwaysLoaded = {"things_find", "page_open"};
        bench.loading.deferOver = 3;
        bench.claude->QueueText("Hello.");
        const TurnReply reply = bench.Say("Hi");

        // Other tools, so another conversation.
        EXPECT_TRUE(reply.newConversation);
        const std::vector<std::string> sent = SentTools(bench.LastRequest());
        EXPECT_EQ(sent.front(), "tool_search_tool_bm25");
        EXPECT_THAT(sent, Contains("things_find"));
        EXPECT_THAT(sent, Contains("page_open"));
        EXPECT_THAT(sent, Contains("cart_add deferred"));
        EXPECT_THAT(sent, Contains("thing_change deferred"));
        EXPECT_THAT(sent, Not(Contains(HasSubstr("staff_find"))));  // not this person's
        // The same tools on the next message, so the same conversation.
        bench.claude->QueueText("Hello again.");
        EXPECT_FALSE(bench.Say("Hi again").newConversation);
        EXPECT_EQ(SentTools(bench.LastRequest()), sent);
    });
}

TEST(AssistantTurnRunnerTest, ASearchIsNoToolCallOfOursAndTheToolItFoundRuns) {
    WithBench("TurnSearchThenCall", [](TurnBench& bench) {
        bench.marked = {"cart_add"};
        const std::string answer = R"([{"type":"text","text":"Let me look."},)"
            + ToolSearch("srvtoolu_1", "add to cart", {"cart_add"}) + ","
            + ToolUse("t1", "cart_add", R"({"text":"mat"})") + "]";
        bench.claude->QueueResponse(ResponseJson(answer, "tool_use"));
        bench.claude->QueueText("It's in your cart.");
        const LogCapture log;

        const TurnReply reply = bench.Say("Add a mat");

        // What was said beside the call that filled the cart is part of the reply.
        EXPECT_EQ(reply.text, "Let me look.\n\nIt's in your cart.");
        EXPECT_THAT(SentTools(bench.claude->GetRequests()[0]), Contains("cart_add deferred"));
        // The one tool ran, once, and is the only one in the steps and the usage.
        EXPECT_THAT(bench.log->calls, ElementsAre("cart_add mat"));
        EXPECT_THAT(reply.steps, ElementsAre("Added it to your cart"));
        EXPECT_EQ(bench.Uses("cart_add"), "1 0");
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM assistant_tool_usage_monthly"), "1");
        // The answer goes back as it came, and only our own call is answered.
        const Claude::MessagesRequest next = bench.LastRequest();
        ASSERT_GE(next.messages.size(), 2u);
        EXPECT_EQ(next.messages[next.messages.size() - 2].contentJson, answer);
        const auto blocks = Claude::RawElements(next.messages.back().contentJson);
        ASSERT_TRUE(blocks);
        ASSERT_EQ(blocks->size(), 2u) << "our call's result, and the note that its words are kept";
        EXPECT_EQ("[" + std::string((*blocks)[0]) + "]",
            UserContent({{"t1", R"({"in_cart":"mat"})", false}}, ""));
        EXPECT_THAT(std::string((*blocks)[1]), HasSubstr(kNoteStart));
        EXPECT_THAT(next.messages.back().contentJson, Not(HasSubstr("srvtoolu_1")));
        EXPECT_EQ(log.Count("event=tool_search conversation="), 1);
        EXPECT_EQ(log.Count("searches=1 found=cart_add"), 1);

        // And on the next message too: Claude has the tool from then on.
        bench.claude->QueueText("Anything else?");
        bench.Say("Thanks");
        EXPECT_THAT(BodyStart(bench.LastRequest()),
            HasSubstr(R"({"role":"assistant","content":)" + answer + "}"));
    });
}

TEST(AssistantTurnRunnerTest, SearchesDontCountAgainstTheTurnsToolCalls) {
    WithBench("TurnSearchesUncounted", [](TurnBench& bench) {
        bench.marked = {"things_find"};
        // Twelve calls are the most a message gets, with a search beside each.
        for (int call = 0; call < 6; ++call) {
            const std::string number = std::to_string(call);
            bench.claude->QueueResponse(ResponseJson(
                "[" + ToolSearch("srvtoolu_a" + number, "things", {"things_find"}) + ","
                    + ToolSearch("srvtoolu_b" + number, "more things", {}) + ","
                    + ToolUse("a" + number, "things_find", R"({"text":"a"})") + ","
                    + ToolUse("b" + number, "things_find", R"({"text":"b"})") + "]",
                "tool_use"));
        }
        bench.claude->QueueText("That's all of them.");

        EXPECT_EQ(bench.Say("Find them all").text, "That's all of them.");
        EXPECT_EQ(bench.log->calls.size(), 12u);
        EXPECT_THAT(bench.LastContent(), Not(HasSubstr("not_run")));
        EXPECT_EQ(bench.Uses("things_find"), "12 0");
    });
}

TEST(AssistantTurnRunnerTest, ASearchThatFindsNothingIsJustPartOfTheAnswer) {
    WithBench("TurnSearchNothing", [](TurnBench& bench) {
        bench.marked = {"cart_add"};
        const std::string answer = "[" + ToolSearch("srvtoolu_1", "unicorns", {})
            + R"(,{"type":"text","text":"I can't help with unicorns."}])";
        bench.claude->QueueResponse(ResponseJson(answer, "end_turn"));

        const TurnReply reply = bench.Say("Book me a unicorn");

        EXPECT_EQ(reply.text, "I can't help with unicorns.");
        EXPECT_THAT(reply.steps, IsEmpty());
        EXPECT_THAT(bench.log->calls, IsEmpty());
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM assistant_tool_usage_monthly"), "0");

        bench.claude->QueueText("A mat I can do.");
        bench.Say("A mat, then");
        const Claude::MessagesRequest next = bench.LastRequest();
        EXPECT_THAT(BodyStart(next), HasSubstr(R"({"role":"assistant","content":)" + answer + "}"));
        // Nothing was left to answer for the search.
        EXPECT_THAT(BodyStart(next), Not(HasSubstr(R"("type":"tool_result")")));
    });
}

TEST(AssistantTurnRunnerTest, AFoundToolThePersonIsntAllowedIsRefusedAsALoadedOneIs) {
    WithBench("TurnSearchNotAllowed", [](TurnBench& bench) {
        // Ann isn't staff. A loaded tool she can't use, asked for by name:
        bench.claude->QueueToolUse("t1", "staff_find", R"({"text":"pay"})");
        bench.claude->QueueText("I can't look that up.");
        bench.Say("What is staff paid?");
        const std::string refusedLoaded = bench.LastContent();
        EXPECT_THAT(refusedLoaded, HasSubstr("not_allowed"));
        EXPECT_THAT(refusedLoaded, HasSubstr(R"("is_error":true)"));

        // The same tool, deferred for those who have it, and found by a search.
        bench.marked = {"staff_find", "thing_change"};
        bench.claude->QueueResponse(ResponseJson(
            "[" + ToolSearch("srvtoolu_1", "staff pay", {"staff_find"}) + ","
                + ToolUse("t1", "staff_find", R"({"text":"pay"})") + "]",
            "tool_use"));
        bench.claude->QueueText("I can't look that up.");
        const TurnReply reply = bench.Say("What is staff paid?");

        EXPECT_THAT(SentTools(bench.claude->GetRequests()[2]), Not(Contains(HasSubstr("staff_find"))));
        EXPECT_EQ(bench.LastContent(), refusedLoaded);
        EXPECT_THAT(reply.steps, IsEmpty());
        EXPECT_EQ(bench.txn.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM assistant_tool_usage_monthly"), "0");

        // One she has, that changes something, still waits for her Confirm: being
        // found is no way around the card.
        bench.claude->QueueResponse(ResponseJson(
            "[" + ToolSearch("srvtoolu_2", "change", {"thing_change"}) + ","
                + ToolUse("t2", "thing_change", R"({"text":"mat"})") + "]",
            "tool_use"));
        const TurnReply card = bench.Say("Change the mat");
        ASSERT_TRUE(card.card);
        EXPECT_THAT(bench.log->calls, ElementsAre("card mat"));
        // And a permission taken away before she presses it stops it.
        bench.person.permissions = {};
        bench.claude->QueueText("You can't change that any more.");
        EXPECT_EQ(bench.Answer(card.card->actionId, true).cardStatus, "failed");
        EXPECT_THAT(bench.log->calls, ElementsAre("card mat"));
    });
}

TEST(AssistantTurnRunnerTest, ASourceWithoutToolSearchGetsEveryToolLoadedAndTheLogSaysSoOnce) {
    WithBench("TurnNoToolSearch", [](TurnBench& bench) {
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        const std::string always = bench.LastRequest().toolsJson;

        ForgetToolSearchWasMissing();
        bench.claude->SetOffersToolSearch(false);
        bench.loading.deferOver = 1;
        bench.marked = {"cart_add"};
        const LogCapture log;
        bench.claude->QueueText("Hello.");
        bench.claude->QueueText("Hello again.");
        const TurnReply first = bench.Say("Hi");
        bench.Say("Hi again");

        EXPECT_FALSE(first.newConversation);
        EXPECT_EQ(bench.LastRequest().toolsJson, always);
        EXPECT_EQ(log.Count("event=tool_search_unavailable"), 1);

        // Where there is tool search, the same settings defer.
        bench.claude->SetOffersToolSearch(true);
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        EXPECT_THAT(SentTools(bench.LastRequest()), Contains("cart_add deferred"));
        EXPECT_EQ(log.Count("event=tool_search_unavailable"), 1);
    });
}

// ---- Picking tools (8.1 to 8.3) ----

// The studio picks tools, and the site's are in areas: finding, the cart and
// changing. The page tools have none.
void TurnOnPicking(TurnBench& bench) {
    bench.secrets->AddSecretTest(Secrets::kAssistantPickTools, "true");
    bench.loading.areas = {{"things_find", "things"}, {"cart_add", "cart"}, {"thing_change", "changes"},
        {"staff_find", "staff"}};
    bench.conversation = bench.Runner().StartConversation(bench.txn);
}

// Every tool the request's messages load, in order.
std::vector<std::string> Loaded(const Claude::MessagesRequest& request) {
    std::vector<std::string> names;
    for (const Claude::Message& message : request.messages) {
        const std::vector<std::string> added = ToolsAdded(message.contentJson);
        if (!added.empty()) EXPECT_EQ(message.role, Claude::Role::System);
        names.insert(names.end(), added.begin(), added.end());
    }
    return names;
}

// A picking call asks for names, and is sent no tools.
bool IsPick(const Claude::MessagesRequest& request) { return request.toolsJson.empty(); }

// The API takes a system message only after a user one, and then an answer or nothing.
void ExpectPlacesTheApiTakes(const Claude::MessagesRequest& request) {
    for (size_t i = 0; i < request.messages.size(); ++i) {
        if (request.messages[i].role != Claude::Role::System) continue;
        ASSERT_GT(i, 0u);
        EXPECT_EQ(request.messages[i - 1].role, Claude::Role::User) << i;
        if (i + 1 < request.messages.size()) {
            EXPECT_EQ(request.messages[i + 1].role, Claude::Role::Assistant) << i;
        }
    }
}

TEST(AssistantTurnRunnerTest, WithPickingOffTheRequestsAreWhatTheyWere) {
    std::vector<std::string> before;
    std::vector<std::string> after;
    const auto chat = [](TurnBench& bench, std::vector<std::string>& bodies) {
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        bench.claude->QueueText("I can't find it.");
        bench.claude->QueueText("Hello.");
        bench.Say("Any mats?");
        bench.Say("Hi");
        for (const Claude::MessagesRequest& request : bench.claude->GetRequests()) {
            EXPECT_FALSE(request.toolChanges);
            std::string body = Claude::BuildRequestBody(request, "m");
            // The time and the person's hash are each run's own.
            for (const char* part : {"It is ", "\"user_id\":\""}) {
                for (size_t at = 0; (at = body.find(part, at)) != std::string::npos; ++at) {
                    body.erase(at, body.find_first_of("\\}", at) - at);
                }
            }
            bodies.push_back(body);
        }
    };
    WithBench("PickOffPlain", [&](TurnBench& bench) { chat(bench, before); });
    WithBench("PickOffAreas", [&](TurnBench& bench) {
        // The app says where its tools belong, and the studio hasn't the setting on.
        bench.loading.areas = {{"things_find", "things"}, {"cart_add", "cart"}, {"thing_change", "changes"}};
        chat(bench, after);
        EXPECT_THAT(bench.LastRequest().toolsJson, Not(HasSubstr("defer_loading")));
    });
    EXPECT_EQ(before.size(), 3u) << "no picking call";
    EXPECT_EQ(after, before);
}

TEST(AssistantTurnRunnerTest, APickedAreaReachesTheModelAndNothingElseDoes) {
    WithBench("PickArea", [](TurnBench& bench) {
        TurnOnPicking(bench);
        bench.secrets->AddSecretTest(Secrets::kAssistantUserProfileId, "uprof_one");
        bench.loading.areas["page_open"] = "things";
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.page.route = "home";
        bench.page.title = "Home";
        bench.claude->QueueText("things_find");
        bench.claude->QueueToolUse("t1", "things_find", R"({"text":"mat"})");
        bench.claude->QueueText("One mat.");
        const LogCapture log;
        const TurnReply reply = bench.Say("Any secret mats?");
        EXPECT_EQ(reply.text, "One mat.");
        EXPECT_FALSE(reply.newConversation);
        EXPECT_THAT(bench.log->calls, ElementsAre("things_find mat"));

        const auto requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 3u);
        EXPECT_TRUE(IsPick(requests[0]));
        EXPECT_FALSE(requests[0].toolChanges);
        EXPECT_EQ(requests[0].userId, requests[1].userId);
        EXPECT_EQ(requests[0].userProfileId, "uprof_one");
        EXPECT_EQ(*requests[0].deadline, bench.now + kLongestPick);
        const std::string asked = Claude::BuildRequestBody(requests[0], "m");
        for (const char* part : {"a member of the public", "Page: home", "Any secret mats?", "thing_change"}) {
            EXPECT_THAT(asked, HasSubstr(part));
        }
        EXPECT_THAT(asked, Not(HasSubstr("staff_find")));

        // The whole area is loaded, in the message with this turn's notices.
        EXPECT_THAT(Loaded(requests[1]), ElementsAre("page_open", "things_find"));
        EXPECT_EQ(requests[1].messages.size(), 2u);
        EXPECT_THAT(requests[1].messages[1].contentJson, HasSubstr("at the studio"));
        EXPECT_TRUE(requests[1].toolChanges);
        const std::vector<std::string> sent = SentTools(requests[1]);
        EXPECT_EQ(sent.front(), "tool_search_tool_bm25") << "what isn't loaded can still be searched for";
        for (const char* deferred : {"things_find deferred", "cart_add deferred", "thing_change deferred"}) {
            EXPECT_THAT(sent, Contains(deferred));
        }
        EXPECT_THAT(sent, Contains("page_show_choices")) << "a tool without an area is always loaded";

        EXPECT_EQ(log.Count("event=pick_tools"), 1);
        EXPECT_EQ(log.Count("result=picked tools=7 areas=things added=2 left_out=0 ms=0"), 1);
        EXPECT_EQ(log.Count("secret"), 0) << "none of the person's words";
    });
}

TEST(AssistantTurnRunnerTest, WhatWasLoadedStaysAndALaterMessageOnlyAddsToIt) {
    WithBench("PickAdds", [](TurnBench& bench) {
        TurnOnPicking(bench);
        const auto say = [&](const std::string& picked) {
            bench.claude->QueueText(picked);
            bench.claude->QueueText("Hello.");
            EXPECT_FALSE(bench.Say("Hi").newConversation);
            return bench.LastRequest();
        };
        // Each message is a new runner, which reads the chat from the database.
        const Claude::MessagesRequest first = say("things_find");
        EXPECT_THAT(Loaded(first), ElementsAre("things_find"));
        const Claude::MessagesRequest second = say("things_find\ncart_add");
        EXPECT_THAT(Loaded(second), ElementsAre("things_find", "cart_add"));
        const Claude::MessagesRequest third = say("cart_add\npage_show_choices");
        EXPECT_THAT(Loaded(third), ElementsAre("things_find", "cart_add")) << "nothing new was needed";
        const Claude::MessagesRequest fourth = say("thing_change");
        EXPECT_THAT(Loaded(fourth), ElementsAre("things_find", "cart_add", "thing_change"));

        // All are loaded, so there's nothing left to ask for.
        const size_t calls = bench.claude->GetRequests().size();
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        EXPECT_EQ(bench.claude->GetRequests().size(), calls + 1);
        const Claude::MessagesRequest fifth = bench.LastRequest();
        for (const Claude::MessagesRequest& request : {second, third, fourth, fifth}) {
            EXPECT_EQ(request.toolsJson, first.toolsJson);
            EXPECT_TRUE(request.toolChanges);
            ExpectPlacesTheApiTakes(request);
        }
        EXPECT_THAT(BodyStart(second), StartsWith(BodyStart(first)));
        EXPECT_THAT(BodyStart(third), StartsWith(BodyStart(second)));
        EXPECT_THAT(BodyStart(fourth), StartsWith(BodyStart(third)));
        EXPECT_THAT(BodyStart(fifth), StartsWith(BodyStart(fourth)));
    });
}

TEST(AssistantTurnRunnerTest, AToolThePersonMayNotUseIsNeitherListedNorLoaded) {
    WithBench("PickNotAllowed", [](TurnBench& bench) {
        TurnOnPicking(bench);
        bench.claude->QueueText("staff_find\ncart_add");
        bench.claude->QueueText("Hello.");
        bench.Say("What is staff paid?");
        const auto requests = bench.claude->GetRequests();
        EXPECT_THAT(Loaded(requests[1]), ElementsAre("cart_add"));
        for (const Claude::MessagesRequest& request : requests) {
            EXPECT_THAT(Claude::BuildRequestBody(request, "m"), Not(HasSubstr("staff_find")));
        }
        // Named alone it's no name at all: everything of their own is loaded.
        bench.claude->QueueText("staff_find");
        bench.claude->QueueText("Hello.");
        bench.Say("And now?");
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("cart_add", "things_find", "thing_change"));
        EXPECT_THAT(Claude::BuildRequestBody(bench.LastRequest(), "m"), Not(HasSubstr("staff_find")));
    });
}

// Each way the picking call can go wrong: every tool is loaded, and the person gets
// an answer and no error.
void ExpectEveryToolLoaded(const char* name, const std::function<void(TurnBench&)>& queue, const char* result) {
    WithBench(name, [&](TurnBench& bench) {
        TurnOnPicking(bench);
        queue(bench);
        bench.claude->QueueText("We open at 9.");
        const LogCapture log;
        const TurnReply reply = bench.Say("When?");
        EXPECT_EQ(reply.outcome, TurnReply::Outcome::Answered);
        EXPECT_EQ(reply.text, "We open at 9.");
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find", "cart_add", "thing_change"));
        EXPECT_THAT(bench.Troubles(), IsEmpty());
        EXPECT_EQ(log.Count(std::string("result=") + result + " tools=7 areas=all added=3"), 1);
    });
}

TEST(AssistantTurnRunnerTest, APickingCallThatFailsLoadsEveryTool) {
    ExpectEveryToolLoaded("PickFails",
        [](TurnBench& bench) { bench.claude->QueueFailure(Claude::Failure::Overloaded, 529); }, "overloaded");
}

TEST(AssistantTurnRunnerTest, APickingCallThatRunsOutOfTimeLoadsEveryTool) {
    ExpectEveryToolLoaded("PickLate", [](TurnBench& bench) {
        bench.claude->QueueFailure(Claude::Failure::DeadlinePassed);
        // It took all it was given, and the answer still has its own time.
        bench.claude->onSend = [&bench, first = true]() mutable {
            if (std::exchange(first, false)) bench.now += kLongestPick;
        };
    }, "deadline_passed");
}

TEST(AssistantTurnRunnerTest, APickingCallThatNamesNothingLoadsEveryTool) {
    ExpectEveryToolLoaded("PickNothing", [](TurnBench& bench) { bench.claude->QueueText("NONE"); }, "none_known");
    ExpectEveryToolLoaded("PickEmpty",
        [](TurnBench& bench) { bench.claude->QueueResponse(ResponseJson("[]", "end_turn")); }, "none_known");
}

TEST(AssistantTurnRunnerTest, WithoutTimeToPickEveryToolIsLoaded) {
    WithBench("PickNoTime", [](TurnBench& bench) {
        TurnOnPicking(bench);
        bench.claude->QueueText("Hello.");
        TurnRunner late = bench.Runner();
        bench.now += kLongestTurn - kLongestPick - kTimeToPutRight;
        EXPECT_EQ(late.AnswerMessage(bench.conversation, "Hi", bench.page).text, "Hello.");
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find", "cart_add", "thing_change"));
    });
}

TEST(AssistantTurnRunnerTest, AnAreaThatWouldReachTheCeilingIsLeftForASearch) {
    WithBench("PickCeiling", [](TurnBench& bench) {
        // Each tool about 36,000 tokens: two fit under the ceiling.
        bench.toolNote = std::string(100'000, 'x');
        TurnOnPicking(bench);
        bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        bench.claude->QueueText("Hello.");
        const LogCapture log;
        EXPECT_EQ(bench.Say("Hi").text, "Hello.");
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find", "cart_add"));
        EXPECT_EQ(log.Count("added=2 left_out=1"), 1);

        // What the chat already has counts: at 60,000 tokens not one more fits.
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("page_open");
        bench.claude->QueueResponse(ResponseJson(R"([{"type":"text","text":"Hello."}])", "end_turn", 60'000));
        bench.Say("Hi");
        bench.claude->QueueText("cart_add");
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        EXPECT_THAT(Loaded(bench.LastRequest()), IsEmpty());
        EXPECT_EQ(bench.LastRequest().toolChoice, Claude::ToolChoice::Auto);
    });
}

TEST(AssistantTurnRunnerTest, AnAnswerThatSaysItCantIsWrittenAgainWithTheToolsItLacked) {
    WithBench("PickAgain", [](TurnBench& bench) {
        TurnOnPicking(bench);
        bench.claude->QueueText("things_find");
        bench.claude->QueueText("I can't change mats.");
        bench.claude->QueueText("thing_change");
        bench.claude->QueueToolUse("c1", "thing_change", R"({"text":"nothing"})");
        // Still a can't, and nobody picks a third time.
        bench.claude->QueueText("It can't be changed: it's so already.");
        const LogCapture log;
        const TurnReply reply = bench.Say("Change the mat");
        EXPECT_EQ(reply.text, "It can't be changed: it's so already.");
        EXPECT_EQ(Shown(bench), "[It can't be changed: it's so already.]");
        EXPECT_THAT(bench.log->calls, ElementsAre("card nothing"));

        const auto requests = bench.claude->GetRequests();
        ASSERT_EQ(requests.size(), 5u);
        EXPECT_TRUE(IsPick(requests[2]));
        EXPECT_THAT(requests[2].messages[0].contentJson, HasSubstr("<answer>\\nI can't change mats."));
        EXPECT_THAT(Loaded(requests[3]), ElementsAre("things_find", "thing_change"));
        ExpectPlacesTheApiTakes(requests[3]);
        // It hears why it's asked again, just before the new tools.
        const std::vector<Claude::Message>& sent = requests[3].messages;
        EXPECT_THAT(sent[sent.size() - 2].contentJson, HasSubstr(std::string(kNowHasMoreTools)));
        EXPECT_THAT(ToolsAdded(sent.back().contentJson), ElementsAre("thing_change"));
        EXPECT_THAT(BodyStart(requests[3]), StartsWith(BodyStart(requests[1])));
        EXPECT_EQ(requests[3].toolsJson, requests[1].toolsJson);
        EXPECT_THAT(bench.Troubles(), IsEmpty());
        EXPECT_EQ(log.Count("event=pick_tools"), 2);
        EXPECT_EQ(log.Count("again=1 result=picked tools=7 areas=changes added=1"), 1);
    });
}

TEST(AssistantTurnRunnerTest, AnAnswerThatSaysItCantStandsWhenThereIsNothingMoreForIt) {
    WithBench("PickAgainStands", [](TurnBench& bench) {
        const auto say = [&](const std::function<void()>& queueSecond) {
            TurnOnPicking(bench);
            bench.claude->QueueText("things_find");
            bench.claude->QueueText("I can't change mats.");
            queueSecond();
            EXPECT_EQ(bench.Say("Change the mat").text, "I can't change mats.");
            EXPECT_EQ(Shown(bench), "[I can't change mats.]");
            EXPECT_THAT(bench.Troubles(), IsEmpty());
            EXPECT_EQ(bench.claude->RepliesLeft(), 0u);
        };
        // What's loaded already, nothing known, and a call that fails.
        say([&] { bench.claude->QueueText("things_find\npage_open"); });
        say([&] { bench.claude->QueueText("NONE"); });
        say([&] { bench.claude->QueueFailure(Claude::Failure::Overloaded, 529); });
        // More tools, but then the model can't be reached: the first answer is shown.
        say([&] {
            bench.claude->QueueText("thing_change");
            bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
        });
        // And with no time to write it again nobody picks.
        say([&] {
            bench.claude->onSend = [&bench, call = 0]() mutable {
                if (++call == 2) bench.now += kLongestTurn - kLongestPick - kTimeToPutRight;
            };
        });
    });
}

// A search in the reply that says it can't has loaded what it found already.
TEST(AssistantTurnRunnerTest, AToolFoundInTheReplyThatSaysItCantIsntLoadedAgain) {
    WithBench("PickAgainFound", [](TurnBench& bench) {
        const auto reply = [](const std::string& found, int64_t tokens) {
            return ResponseJson("[" + ToolSearch("s1", "change", {found})
                + R"(,{"type":"text","text":"I can't change that mat: it's sold."}])", "end_turn", tokens);
        };
        const auto start = [&] {
            TurnOnPicking(bench);
            bench.claude->QueueText("things_find");
        };
        start();
        // Another tool of the same area isn't a reason to write it again either.
        bench.loading.areas["cart_add"] = "changes";
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueResponse(reply("thing_change", 1'000));
        bench.claude->QueueText("thing_change");
        EXPECT_EQ(bench.Say("Change the mat").text, "I can't change that mat: it's sold.");
        EXPECT_EQ(bench.claude->GetRequests().size(), 3u) << "two picks and one answer";
        EXPECT_EQ(Shown(bench), "[I can't change that mat: it's sold.]");

        // One the search didn't find is loaded, without the one it did.
        start();
        bench.claude->QueueResponse(reply("thing_change", 1'000));
        bench.claude->QueueText("thing_change\ncart_add");
        bench.claude->QueueText("It's sold, so I can add one to your cart.");
        EXPECT_EQ(bench.Say("Change the mat").text, "It's sold, so I can add one to your cart.");
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find", "cart_add"));

        // With everything loaded nobody is asked.
        start();
        bench.loading.areas["cart_add"] = "things";
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueResponse(reply("thing_change", 1'000));
        const size_t before = bench.claude->GetRequests().size();
        EXPECT_EQ(bench.Say("Change the mat").text, "I can't change that mat: it's sold.");
        EXPECT_EQ(bench.claude->GetRequests().size(), before + 2);

        // What that reply's prompt took, with what it found, leaves no room for more.
        start();
        bench.claude->QueueResponse(reply("thing_change", kPromptCeilingTokens - kLookupRoomTokens));
        bench.claude->QueueText("cart_add");
        EXPECT_EQ(bench.Say("Change the mat").text, "I can't change that mat: it's sold.");
        EXPECT_EQ(bench.claude->RepliesLeft(), 0u);
    });
}

TEST(AssistantTurnRunnerTest, NobodyPicksAgainWhenTheModelCouldntUseWhatIsFound) {
    WithBench("PickAgainSteps", [](TurnBench& bench) {
        const auto say = [&](int lookups) {
            TurnOnPicking(bench);
            bench.claude->QueueText("things_find");
            for (int i = 0; i < lookups; ++i) {
                bench.claude->QueueToolUse("t" + std::to_string(i), "things_find", R"({"text":"mat"})");
            }
            bench.claude->QueueText("I can't change mats.");
            const size_t before = bench.claude->GetRequests().size();
            EXPECT_EQ(bench.Say("Change the mat").text, "I can't change mats.");
            return bench.claude->GetRequests().size() - before;
        };
        // The pick, the lookups and the answer: the call after it would be the last,
        // which has no tools.
        EXPECT_EQ(say(kMostModelCalls - 2), static_cast<size_t>(kMostModelCalls));
        EXPECT_EQ(say(kMostModelCalls - 1), static_cast<size_t>(kMostModelCalls + 1));
        // One lookup fewer, and there's a pick again (which has no reply left here).
        EXPECT_EQ(say(kMostModelCalls - 3), static_cast<size_t>(kMostModelCalls));
        EXPECT_TRUE(IsPick(bench.LastRequest()));
    });
}

// Written without tools, the answer is the turn's last: new ones would be no use to it.
TEST(AssistantTurnRunnerTest, NobodyPicksAgainForAnAnswerWrittenWithoutTools) {
    WithBench("PickAgainNoTools", [](TurnBench& bench) {
        const auto say = [&](const std::string& beforeTheAnswer) {
            TurnOnPicking(bench);
            bench.claude->QueueText("things_find");
            bench.claude->QueueResponse(beforeTheAnswer);
            bench.claude->QueueText("I can't change mats.");
            const size_t before = bench.claude->GetRequests().size();
            EXPECT_EQ(bench.Say("Change the mat").text, "I can't change mats.");
            EXPECT_EQ(bench.claude->GetRequests().size() - before, 3u) << "the pick and the model's two calls";
            EXPECT_EQ(bench.LastRequest().toolChoice, Claude::ToolChoice::None);
        };
        // All the tool calls a turn has.
        std::string calls;
        for (int i = 0; i < kMostToolCalls; ++i) {
            calls += (i > 0 ? "," : "") + ToolUse("t" + std::to_string(i), "things_find", R"({"text":"a"})");
        }
        say(ResponseJson("[" + calls + "]", "tool_use"));
        // A prompt at its ceiling.
        say(Call("full", "things_find", "a", kPromptCeilingTokens));
        // An answer that came back empty, and was asked for once more.
        say(kEmptyReply);
    });
}

TEST(AssistantTurnRunnerTest, AnAnswerWrittenAgainIsStillLookedAtOnce) {
    WithBench("PickThenLook", [](TurnBench& bench) {
        TurnOnPicking(bench);
        TurnOnSecondLook(bench);
        bench.claude->QueueText("things_find");
        bench.claude->QueueText("I can't change mats.");
        bench.claude->QueueText("thing_change");
        bench.claude->QueueText("Mats are blue.");
        bench.claude->QueueText("\"blue\" | they're red | WRONG");
        bench.claude->QueueText("Mats are red.");
        EXPECT_EQ(bench.Say("Change the mat").text, "Mats are red.");
        EXPECT_EQ(Shown(bench), "[Mats are red.]");
        EXPECT_EQ(bench.claude->GetRequests().size(), 6u);
    });
}

TEST(AssistantTurnRunnerTest, ACardsAnswerKeepsWhatWasLoadedAndPicksOnlyForACant) {
    WithBench("PickCard", [](TurnBench& bench) {
        TurnOnPicking(bench);
        bench.claude->QueueText("thing_change");
        TurnReply card = bench.Card("a");
        bench.claude->QueueText("Done.");
        EXPECT_EQ(bench.Answer(card.card->actionId, true).text, "Done.");
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("thing_change"));
        EXPECT_TRUE(bench.LastRequest().toolChanges);
        EXPECT_EQ(bench.claude->GetRequests().size(), 3u);

        bench.claude->QueueText("thing_change");
        card = bench.Card("refuse");
        bench.claude->QueueText("I can't: it closed.");
        bench.claude->QueueText("cart_add");
        bench.claude->QueueText("It closed, so I can add one to your cart.");
        bench.page.route = "booking";
        EXPECT_EQ(bench.Answer(card.card->actionId, true).text, "It closed, so I can add one to your cart.");
        // That pick too reads who is asking, when, and the page the card was answered on.
        const auto requests = bench.claude->GetRequests();
        const Claude::MessagesRequest& pick = requests[requests.size() - 2];
        ASSERT_TRUE(IsPick(pick));
        for (const char* part : {"Who is asking: a member of the public", "It is ", "Page: booking"}) {
            EXPECT_THAT(pick.messages[0].contentJson, HasSubstr(part));
        }
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("thing_change", "cart_add"));

        // Tools that changed since the card was shown aren't the chat's, so none is added.
        bench.claude->QueueText("thing_change");
        card = bench.Card("b");
        bench.toolNote = " More.";
        const size_t calls = bench.claude->GetRequests().size();
        bench.claude->QueueText("I can't say more.");
        EXPECT_EQ(bench.Answer(card.card->actionId, true).text, "I can't say more.");
        EXPECT_EQ(bench.claude->GetRequests().size(), calls + 1);
    });
}

// The API refuses a stored tool_addition sent without its header.
TEST(AssistantTurnRunnerTest, AChatThatLoadedToolsSaysSoAlsoOncePickingIsOff) {
    WithBench("PickTurnedOff", [](TurnBench& bench) {
        const auto answerAfter = [&](const std::string& text, const std::function<void()>& change) {
            TurnOnPicking(bench);
            bench.claude->QueueText("thing_change");
            const TurnReply card = bench.Card(text);
            change();
            bench.claude->QueueText("Done.");
            EXPECT_EQ(bench.Answer(card.card->actionId, true).text, "Done.");
            EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("thing_change"));
            EXPECT_TRUE(bench.LastRequest().toolChanges);
        };
        answerAfter("a", [&] { bench.secrets->AddSecretTest(Secrets::kAssistantPickTools, "false"); });
        answerAfter("b", [&] { bench.loading.pickOver = 100; });
    });
}

// The API counts a loaded tool only in its next answer, so until then we do.
TEST(AssistantTurnRunnerTest, ToolsLoadedSinceTheLastAnswerCountTowardTheCeiling) {
    WithBench("PickUncounted", [](TurnBench& bench) {
        bench.toolNote = std::string(100'000, 'x');  // each tool about 36,000 tokens
        // A chat of `tokens`, then a tool loaded for an answer that never came.
        const auto loadWithoutAnswer = [&](int64_t tokens) {
            TurnOnPicking(bench);
            bench.claude->QueueText("page_open");
            bench.claude->QueueResponse(
                ResponseJson(R"([{"type":"text","text":"Hello."}])", "end_turn", tokens));
            bench.Say("Hi");
            bench.claude->QueueText("things_find");
            bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
            bench.Say("Any mats?");
            EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find"));
        };
        // A second one doesn't fit beside it, as it would in the 40,000 alone.
        loadWithoutAnswer(40'000);
        bench.claude->QueueText("cart_add");
        bench.claude->QueueText("Hello.");
        EXPECT_FALSE(bench.Say("Add a mat").newConversation);
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find"));

        // Also before any answer has been counted: two fit, and then no third.
        TurnOnPicking(bench);
        for (const char* tool : {"things_find", "cart_add", "thing_change"}) {
            bench.claude->QueueText(tool);
            bench.claude->QueueFailure(Claude::Failure::Overloaded, 529);
            EXPECT_FALSE(bench.Say(std::string("Use ") + tool).newConversation);
        }
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find", "cart_add"));

        // And a chat that is full with it starts again.
        loadWithoutAnswer(49'000);
        const int64_t full = bench.conversation;
        bench.claude->QueueText("page_open");
        bench.claude->QueueText("Hello.");
        EXPECT_TRUE(bench.Say(std::string(5'000, 'a')).newConversation);
        bench.conversation = full;
        EXPECT_EQ(bench.Status(), "capped");
    });
}

TEST(AssistantTurnRunnerTest, SomeoneWithFewToolsGetsThemAllAndNobodyPicks) {
    WithBench("PickFew", [](TurnBench& bench) {
        TurnOnPicking(bench);
        bench.loading.pickOver = 7;  // as many as Ann has
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("I can't say.");
        bench.Say("Hi");
        EXPECT_EQ(bench.claude->GetRequests().size(), 1u);
        EXPECT_THAT(bench.LastRequest().toolsJson, Not(HasSubstr("defer_loading")));
        EXPECT_FALSE(bench.LastRequest().toolChanges);
        bench.loading.pickOver = 6;
        bench.claude->QueueText("things_find");
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        EXPECT_THAT(Loaded(bench.LastRequest()), ElementsAre("things_find"));
    });
}

TEST(AssistantTurnRunnerTest, ThePickingCallCountsTowardTheBudget) {
    WithBench("PickCost", [](TurnBench& bench) {
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        const int64_t without = std::stoll(bench.Field(DbSchema::kAssistantConversationsCostMicros));
        ASSERT_GT(without, 0);
        const auto month = [&] {
            return std::stoll(bench.txn.RunSqlStatementReturningOneValue(
                "SELECT SUM(cost_micros) FROM assistant_usage_monthly"));
        };
        const int64_t before = month();
        TurnOnPicking(bench);
        bench.claude->QueueText("things_find");
        bench.claude->QueueText("Hello.");
        bench.Say("Hi there");
        EXPECT_EQ(std::stoll(bench.Field(DbSchema::kAssistantConversationsCostMicros)), 2 * without);
        EXPECT_EQ(month() - before, 2 * without);
    });
}

TEST(AssistantTurnRunnerTest, ASourceThatCantLoadToolsLaterGetsThemAllAndTheLogSaysSoOnce) {
    WithBench("PickNoChanges", [](TurnBench& bench) {
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        const std::string always = bench.LastRequest().toolsJson;
        ForgetToolSearchWasMissing();
        bench.claude->SetOffersToolChanges(false);
        const LogCapture log;
        TurnOnPicking(bench);
        bench.claude->QueueText("I can't say.");
        bench.claude->QueueText("Hello.");
        bench.Say("Hi");
        bench.Say("Hi");
        EXPECT_EQ(bench.claude->GetRequests().size(), 3u) << "nobody picks";
        EXPECT_EQ(bench.LastRequest().toolsJson, always);
        EXPECT_FALSE(bench.LastRequest().toolChanges);
        EXPECT_EQ(log.Count("event=pick_tools_unavailable"), 1);
        EXPECT_EQ(log.Count("event=tool_search_unavailable"), 0);
    });
}

TEST(AssistantTurnRunnerTest, WhatStudiosShareIsSentFirstAndIsPartOfWhatASecondLookKnows) {
    WithBench("SharedText", [](TurnBench& bench) {
        bench.context->shared = "How every studio works, for a ";
        TurnOnSecondLook(bench);
        bench.conversation = bench.Runner().StartConversation(bench.txn);
        bench.claude->QueueText("Hello.");
        bench.claude->QueueText("NONE");
        bench.Say("Hi");
        const auto requests = bench.claude->GetRequests();
        ASSERT_EQ(requests[0].system.size(), 3u);
        EXPECT_EQ(requests[0].system[0].text, "How every studio works, for a member");
        EXPECT_EQ(bench.context->sharedPermissions, bench.person.permissions);
        EXPECT_EQ(requests[0].system[0].cache, Claude::CacheLifetime::OneHour);
        EXPECT_EQ(requests[0].system[1].text, RulesText("Test Studio"));
        EXPECT_EQ(requests[0].system[2].text, "The studio opens at 9.");
        EXPECT_THAT(requests[1].system[1].text, HasSubstr("for a member\n\nThe studio opens at 9."));
        EXPECT_THAT(requests[1].system[1].text, Not(HasSubstr("You are the helpdesk")));
    });
}

}  // namespace
}  // namespace Assistant
