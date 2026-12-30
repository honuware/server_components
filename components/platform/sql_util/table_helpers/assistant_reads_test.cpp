#include "sql_util/table_helpers/assistant_reads.h"

#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_actions.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_person_usage_daily.h"
#include "sql_util/table_helpers/assistant_tool_usage_monthly.h"
#include "sql_util/table_helpers/assistant_usage_monthly.h"
#include "sql_util/table_helpers/assistant_visitor_usage_daily.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(AssistantReadsTableTest, UsageComesByMonthFromTheOneAskedFor) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsUsage", [&](Transaction& transaction) {
        AssistantUsageMonthly usage(testDb.GetDatabaseHelper());
        AssistantUsage one;
        one.messages = 1;
        usage.Add(transaction, 3000, "staff", one);
        usage.Add(transaction, 1000, "staff", one);
        usage.Add(transaction, 2000, "member", one);
        const KeyValueTableArray rows = AssistantReads().GetUsageSince(transaction, 2000);
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(rows[0].at("month_date_us"), "2000");
        EXPECT_EQ(rows[1].at("month_date_us"), "3000");
    });
}

TEST(AssistantReadsTableTest, SomeoneAtTheirLimitCountsOnceInTheTierTheySentAsLast) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsLimit", [&](Transaction& transaction) {
        AssistantPersonUsageDaily daily(testDb.GetDatabaseHelper());
        const int64_t promoted = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t member = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        daily.AddMessage(transaction, promoted, 100, "member");
        daily.AddMessage(transaction, promoted, 200, "staff");
        daily.AddMessage(transaction, member, 50, "member");  // last month
        daily.AddMessage(transaction, member, 200, "member");

        const AssistantReads reads;
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "staff", 2), 1);
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "staff", 3), 0);
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "member", 1), 1);
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "member", 2), 0);
    });
}

TEST(AssistantReadsTableTest, VisitorsAtTheirLimitAreCountedByTheirBrowser) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsVisitorLimit", [&](Transaction& transaction) {
        AssistantVisitorUsageDaily daily(testDb.GetDatabaseHelper());
        const auto send = [&](std::string_view browser, int64_t dayDateUs) {
            daily.AddMessage(
                transaction, DbSchema::kAssistantVisitorUsageDailyByBrowser, browser, dayDateUs);
            daily.AddMessage(
                transaction, DbSchema::kAssistantVisitorUsageDailyByAddress, "network", dayDateUs);
        };
        send("a", 100);
        send("a", 200);
        send("b", 50);  // last month
        send("b", 200);

        const AssistantReads reads;
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "visitor", 1), 2);
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "visitor", 2), 1);
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "visitor", 3), 0)
            << "their network's messages aren't a visitor's";
        EXPECT_EQ(reads.CountPeopleAtLimit(transaction, 100, "member", 1), 0);
    });
}

TEST(AssistantReadsTableTest, OnlyAThumbsDownFlagsAConversation) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsFlagged", [&](Transaction& transaction) {
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const auto conversation = [&](std::string_view first, std::string_view second) {
            const int64_t id = conversations.AddConversation(transaction, person, "member", "t", "s");
            int position = 0;
            for (std::string_view feedback : {first, second}) {
                const int64_t message = messages.AddMessage(transaction, {
                    .conversationId = id, .position = position++, .role = "assistant",
                    .contentJson = "[]", .displayText = "Hi" });
                messages.SetFeedback(transaction, message, feedback, "");
            }
            return id;
        };
        const int64_t twice = conversation("down", "down");
        const int64_t liked = conversation("up", "");
        const int64_t once = conversation("up", "down");

        const AssistantReads reads;
        const KeyValueTableArray flagged = reads.GetFlagged(transaction, 0, 10);
        ASSERT_EQ(flagged.size(), 2u);
        EXPECT_EQ(flagged[0].at("id"), std::to_string(once));
        EXPECT_EQ(flagged[0].at("flags"), "1");
        EXPECT_EQ(flagged[1].at("id"), std::to_string(twice));
        EXPECT_EQ(flagged[1].at("flags"), "2");
        EXPECT_EQ(flagged[1].at("tier"), "member");
        EXPECT_EQ(reads.GetFlagged(transaction, 0, 1).size(), 1u);
        EXPECT_EQ(reads.GetFlagged(transaction, once, 10).front().at("id"), std::to_string(twice));

        EXPECT_EQ(reads.GetFlaggedConversation(transaction, twice).at("flags"), "2");
        EXPECT_TRUE(reads.GetFlaggedConversation(transaction, liked).empty());
        EXPECT_TRUE(reads.GetFlaggedConversation(transaction, once + 1000).empty());
    });
}

TEST(AssistantReadsTableTest, TheTurnBeingAnsweredAndItsConfirmedCardAreFound) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsTurn", [&](Transaction& transaction) {
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        AssistantActions actions(testDb.GetDatabaseHelper());
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t other = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        const int64_t current = conversations.AddConversation(transaction, person, "staff", "t", "s");
        const int64_t dead = conversations.AddConversation(transaction, person, "staff", "t", "s");

        const AssistantReads reads;
        EXPECT_EQ(reads.GetAnsweringConversation(transaction, person), 0);
        conversations.StartTurn(transaction, dead, 1000);
        conversations.StartTurn(transaction, current, 2000);
        EXPECT_EQ(reads.GetAnsweringConversation(transaction, person), current);
        EXPECT_EQ(reads.GetAnsweringConversation(transaction, other), 0);

        const auto add = [&](const std::string& use, const std::string& tool) {
            return actions.AddPendingAction(transaction, current, person, use, tool, "{}", "{}");
        };
        const int64_t action = add("t1", "send");
        const int64_t elsewhere = add("t2", "other");
        EXPECT_TRUE(reads.GetConfirmedAction(transaction, current, "send").empty()) << "still waiting";
        actions.Decide(transaction, action, DbSchema::kAssistantActionsStatusConfirmed);
        actions.Decide(transaction, elsewhere, DbSchema::kAssistantActionsStatusConfirmed);
        EXPECT_EQ(reads.GetConfirmedAction(transaction, current, "send").at("id"), std::to_string(action));
        EXPECT_TRUE(reads.GetConfirmedAction(transaction, dead, "send").empty());
        actions.SetResult(transaction, action, DbSchema::kAssistantActionsStatusDone, "{}");
        EXPECT_TRUE(reads.GetConfirmedAction(transaction, current, "send").empty()) << "it has run";
    });
}

TEST(AssistantReadsTableTest, EarlierRepliesCallingAToolAreTheSamePersonsFromBeforeThisConversation) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsEarlier", [&](Transaction& transaction) {
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t other = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        const std::string calls = R"([{"type":"tool_use","name":"pick","input":{}}])";
        const auto conversation = [&](int64_t whose) {
            const int64_t id = conversations.AddConversation(transaction, whose, "staff", "t", "s");
            int position = 0;
            const auto add = [&](const std::string& role, const std::string& content) {
                messages.AddMessage(transaction, {.conversationId = id, .position = position++,
                    .role = role, .contentJson = content, .displayText = "Hi"});
            };
            add("user", calls);
            add("assistant", "[]");
            add("assistant", calls);
            return id;
        };
        const int64_t first = conversation(person);
        const int64_t second = conversation(person);
        conversation(other);
        const int64_t current = conversation(person);
        conversation(person);

        const AssistantReads reads;
        const KeyValueTableArray found = reads.GetEarlierRepliesCalling(transaction, current, "pick");
        ASSERT_EQ(found.size(), 2u);
        EXPECT_EQ(found[0].at("conversation_id"), std::to_string(first));
        EXPECT_EQ(found[1].at("conversation_id"), std::to_string(second));
        EXPECT_EQ(found[0].at("role"), "assistant");
        EXPECT_EQ(found[0].at("content_json"), calls);
        EXPECT_TRUE(reads.GetEarlierRepliesCalling(transaction, first, "pick").empty());
        EXPECT_TRUE(reads.GetEarlierRepliesCalling(transaction, current, "other").empty());
    });
}

TEST(AssistantReadsTableTest, WhatWentWrongIsListedAndOnlyTheirOwnOrASharedFlagIsReadable) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsTroubled", [&](Transaction& transaction) {
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        AssistantMessages messages(testDb.GetDatabaseHelper());
        AssistantConversationTroubles troubles;
        const int64_t admin = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t other = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        const int64_t visitor = AskerIdOfVisitor(
            AssistantVisitors(testDb.GetDatabaseHelper()).Acknowledge(transaction, "k", "a", 1));
        const auto add = [&](int64_t whose, bool flagged) {
            const int64_t id = conversations.AddConversation(
                transaction, whose, whose < 0 ? "visitor" : "member", "t", "s");
            const int64_t message = messages.AddMessage(transaction, {.conversationId = id,
                .position = 0, .role = "assistant", .contentJson = "[]", .displayText = "Hi"});
            if (flagged) messages.SetFeedback(transaction, message, "down", "");
            return id;
        };
        const int64_t mine = add(admin, true);
        const int64_t theirs = add(other, false);
        troubles.AddTrouble(transaction, theirs, "no_words");
        troubles.AddTrouble(transaction, theirs, "asked_again");
        const int64_t flagged = add(other, true);
        const int64_t visitors = add(visitor, false);
        troubles.AddTrouble(transaction, visitors, "out_of_time");
        const int64_t fine = add(admin, false);

        const AssistantReads reads;
        // "id troubles flags readable" of each, in order.
        const auto list = [&](bool shares, int64_t before, int64_t limit) {
            std::vector<std::string> lines;
            const KeyValueTableArray rows = reads.GetTroubled(transaction, admin, shares, before, limit);
            for (const KeyValueTable& row : rows) {
                lines.push_back(row.at("id") + " " + row.at("troubles") + " " + row.at("flags") + " "
                    + row.at("readable"));
                EXPECT_EQ(row.size(), 7u) << "nothing that says whose it is";
            }
            return lines;
        };
        const std::string visitorsLine = std::to_string(visitors) + " out_of_time 0 f";
        const std::string theirsLine = std::to_string(theirs) + " no_words,asked_again 0 f";
        const std::string mineLine = std::to_string(mine) + "  1 t";
        const std::string flaggedLine = std::to_string(flagged) + "  1 t";
        using Lines = std::vector<std::string>;
        EXPECT_EQ(list(true, 0, 10), (Lines{visitorsLine, flaggedLine, theirsLine, mineLine}));
        EXPECT_EQ(list(false, 0, 10), (Lines{visitorsLine, theirsLine, mineLine}))
            << "their thumbs-down isn't told where they aren't shared";
        EXPECT_EQ(list(true, 0, 1), Lines{visitorsLine});
        EXPECT_EQ(list(true, theirs, 10), Lines{mineLine});

        const auto readable = [&](bool shares, int64_t id) {
            return !reads.GetReadableConversation(transaction, admin, shares, id).empty();
        };
        for (bool shares : {true, false}) {
            EXPECT_TRUE(readable(shares, mine));
            EXPECT_TRUE(readable(shares, fine)) << "their own, whether or not it went wrong";
            EXPECT_EQ(readable(shares, flagged), shares);
            EXPECT_FALSE(readable(shares, theirs));
            EXPECT_FALSE(readable(shares, visitors));
            EXPECT_FALSE(readable(shares, fine + 1000));
        }
    });
}

TEST(AssistantReadsTableTest, RepliesWithCallsAndTheSitesToolNamesAreFound) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsCalls", [&](Transaction& transaction) {
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const std::string calls = R"([{"type":"tool_use","name":"pick","input":{}}])";
        const auto conversation = [&] {
            const int64_t id = conversations.AddConversation(transaction, person, "staff", "t", "s");
            messages.AddMessage(transaction, {.conversationId = id, .position = 0, .role = "user", .contentJson = calls});
            messages.AddMessage(transaction, {.conversationId = id, .position = 1, .role = "assistant", .contentJson = "[]"});
            messages.AddMessage(transaction, {.conversationId = id, .position = 2, .role = "assistant", .contentJson = calls});
            return id;
        };
        const int64_t first = conversation();
        conversation();
        const int64_t last = conversation();

        const AssistantReads reads;
        const KeyValueTableArray replies = reads.GetRepliesWithCalls(transaction, {last, first});
        ASSERT_EQ(replies.size(), 2u);
        EXPECT_EQ(replies[0].at("conversation_id"), std::to_string(first));
        EXPECT_EQ(replies[1].at("conversation_id"), std::to_string(last));
        EXPECT_EQ(replies[0].at("content_json"), calls);
        EXPECT_TRUE(reads.GetRepliesWithCalls(transaction, {}).empty());

        AssistantToolUsageMonthly usage(testDb.GetDatabaseHelper());
        usage.AddCall(transaction, 1000, "find", false);
        usage.AddCall(transaction, 2000, "find", false);
        AssistantActions(testDb.GetDatabaseHelper())
            .AddPendingAction(transaction, first, person, "t1", "send", "{}", "{}");
        std::set<std::string> names;
        const KeyValueTableArray rows = reads.GetToolNames(transaction);
        for (const KeyValueTable& row : rows) names.insert(row.at("tool_name"));
        EXPECT_EQ(rows.size(), 2u);
        EXPECT_EQ(names, (std::set<std::string>{"find", "send"}));
    });
}

TEST(AssistantReadsTableTest, WordsSinceAreOneAskersOwnNewestFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantReadsWords", [&](Transaction& transaction) {
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        AssistantMessages messages(testDb.GetDatabaseHelper());
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t visitor = AskerIdOfVisitor(
            AssistantVisitors(testDb.GetDatabaseHelper()).Acknowledge(transaction, "k", "a", 1));
        const auto say = [&](int64_t whose, const std::string& words, int64_t atUs) {
            const int64_t id = conversations.AddConversation(
                transaction, whose, whose < 0 ? "visitor" : "member", "t", "s");
            int position = 0;
            for (const char* role : {"user", "assistant"}) {
                const int64_t message = messages.AddMessage(transaction, {.conversationId = id,
                    .position = position++, .role = role, .contentJson = "[]", .displayText = words});
                transaction.RunSqlStatement("UPDATE assistant_messages SET created_us = $1 WHERE id = $2",
                    std::to_string(atUs), std::to_string(message));
            }
            return id;
        };
        say(person, "Too old", 1000);
        const int64_t first = say(person, "First", 1001);
        const int64_t visitors = say(visitor, "Visitor", 1001);
        say(person, "", 1002);  // tools' results
        const int64_t second = say(person, "Second", 1003);

        const AssistantReads reads;
        const KeyValueTableArray mine = reads.GetWordsSince(transaction, person, 1000);
        ASSERT_EQ(mine.size(), 2u);
        EXPECT_EQ(mine[0].at("conversation_id"), std::to_string(second));
        EXPECT_EQ(mine[0].at("display_text"), "Second");
        EXPECT_EQ(mine[1].at("conversation_id"), std::to_string(first));
        const KeyValueTableArray theirs = reads.GetWordsSince(transaction, visitor, 1000);
        ASSERT_EQ(theirs.size(), 1u);
        EXPECT_EQ(theirs[0].at("conversation_id"), std::to_string(visitors));
    });
}

}  // namespace
}  // namespace TableHelpers
