#include "business_logic/assistant/assistant_limits.h"

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pqxx/pqxx>

#include "db_schema/admin_alerts.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/auth_events.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "sql_util/table_helpers/admin_alerts.h"
#include "sql_util/table_helpers/auth_events.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"
#include "test/src/util/test_clock.h"
#include "util/clock.h"
#include "util/date_time_util.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr const char* kPacific = "America/Los_Angeles";
constexpr const char* kNoon = "2026-12-15T12:00:00-08:00";

int64_t At(std::string_view iso8601) {
    return Util::ParseIso8601Us(iso8601).value();
}

// Limits nothing in these tests reaches, unless a test sets its own.
AssistantSettings RoomySettings() {
    AssistantSettings settings;
    for (Tier tier : kTiers) {
        settings.For(tier).dailyMessages = 1000;
    }
    settings.monthlyBudgetCents = 2500;
    return settings;
}

struct Person {
    int64_t id = 0;
    int64_t conversation = 0;
};

Person AddPerson(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& name) {
    Person person;
    person.id = testDb.AddPerson(transaction, name + "@example.com", name, "Test", "h");
    person.conversation = TableHelpers::AssistantConversations(testDb.GetDatabaseHelper())
        .AddConversation(transaction, person.id, DbSchema::kAssistantTierMember, "t", "s");
    return person;
}

AssistantLimits MakeLimits(TestDatabaseUtil& testDb, const AssistantSettings& settings) {
    return AssistantLimits(testDb.GetDatabaseHelper(), settings, kPacific,
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
}

// A whole turn: sent, answered, over.
TurnDecision Send(Transaction& transaction, AssistantLimits& limits, Tier tier, const Person& person) {
    const TurnDecision decision = limits.StartTurn(transaction, tier, person.id, person.conversation);
    if (decision.Allowed()) {
        limits.FinishTurn(transaction, person.conversation, decision.startedUs);
    }
    return decision;
}

void Spend(Transaction& transaction, AssistantLimits& limits, const Person& person, int64_t cents,
           Tier tier = Tier::Member) {
    limits.RecordModelCall(transaction, tier, person.conversation, {}, cents * 10'000, false);
}

std::vector<std::string> Alerts(Transaction& transaction, TestDatabaseUtil& testDb) {
    std::vector<std::string> alerts;
    for (const KeyValueTable& row :
         TableHelpers::AdminAlerts(testDb.GetDatabaseHelper()).GetAdminAlertsSince(transaction, 0)) {
        alerts.push_back(row.at(std::string(DbSchema::kAdminAlertsDescription)));
    }
    return alerts;
}

// Someone signed out, at an address, with a conversation.
Person AddVisitor(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& key,
                  const std::string& address) {
    Person visitor;
    visitor.id = TableHelpers::AskerIdOfVisitor(
        TableHelpers::AssistantVisitors(testDb.GetDatabaseHelper())
            .Acknowledge(transaction, key, address, 1));
    visitor.conversation = TableHelpers::AssistantConversations(testDb.GetDatabaseHelper())
        .AddConversation(transaction, visitor.id, DbSchema::kAssistantTierVisitor, "t", "s");
    return visitor;
}

TEST(AssistantLimitsTest, AVisitorsDayAndTheirAddresssAtTheirEdges) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsVisitorDay", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Visitor).dailyMessages = 2;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person first = AddVisitor(transaction, testDb, "1", "home");
        EXPECT_EQ(limits.CheckAddress(transaction, "home").messagesLeft, 1);

        EXPECT_EQ(Send(transaction, limits, Tier::Visitor, first).messagesLeft, 1);
        EXPECT_EQ(Send(transaction, limits, Tier::Visitor, first).messagesLeft, 0);
        const TurnDecision own = Send(transaction, limits, Tier::Visitor, first);
        EXPECT_EQ(own.limit, Limit::PersonDay);
        EXPECT_FALSE(own.wholeAddress);
        EXPECT_EQ(own.message, "You've sent today's 2 messages. More tomorrow.");

        // Fresh cookies on the same network share three times as many: 6.
        const Person second = AddVisitor(transaction, testDb, "2", "home");
        EXPECT_TRUE(Send(transaction, limits, Tier::Visitor, second).Allowed());
        EXPECT_TRUE(Send(transaction, limits, Tier::Visitor, second).Allowed());
        const Person third = AddVisitor(transaction, testDb, "3", "home");
        EXPECT_TRUE(Send(transaction, limits, Tier::Visitor, third).Allowed());
        EXPECT_EQ(limits.CheckAddress(transaction, "home").messagesLeft, 0);
        EXPECT_EQ(Send(transaction, limits, Tier::Visitor, third).messagesLeft, 0);

        const Person fourth = AddVisitor(transaction, testDb, "4", "home");
        const TurnDecision address = Send(transaction, limits, Tier::Visitor, fourth);
        EXPECT_EQ(address.limit, Limit::PersonDay);
        EXPECT_TRUE(address.wholeAddress);
        EXPECT_EQ(address.message, "People on this network have sent today's 6 messages. More tomorrow.");
        EXPECT_EQ(address.resetsUs, At("2026-12-16T00:00:00-08:00"));
        EXPECT_TRUE(limits.CheckAddress(transaction, "home").wholeAddress);

        // Another network, and people with accounts, carry on.
        EXPECT_TRUE(Send(transaction, limits, Tier::Visitor,
                         AddVisitor(transaction, testDb, "5", "work")).Allowed());
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, AddPerson(transaction, testDb, "a")).Allowed());
        // Moving to another network brings the visitor's own count along.
        TableHelpers::AssistantVisitors(testDb.GetDatabaseHelper())
            .SetAddress(transaction, TableHelpers::VisitorIdOfAsker(first.id), "work");
        EXPECT_EQ(limits.Check(transaction, Tier::Visitor, first.id).limit, Limit::PersonDay);
    });
}

TEST(AssistantLimitsTest, AVisitorsMonthAndTheirAddresssAtTheirEdges) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsVisitorMonth", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Visitor).monthlyMessages = 1;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person first = AddVisitor(transaction, testDb, "1", "home");
        EXPECT_EQ(Send(transaction, limits, Tier::Visitor, first).messagesLeft, 0);
        EXPECT_EQ(Send(transaction, limits, Tier::Visitor, first).limit, Limit::PersonMonth);

        for (const char* key : { "2", "3" }) {
            EXPECT_TRUE(Send(transaction, limits, Tier::Visitor,
                             AddVisitor(transaction, testDb, key, "home")).Allowed());
        }
        const TurnDecision address = Send(
            transaction, limits, Tier::Visitor, AddVisitor(transaction, testDb, "4", "home"));
        EXPECT_EQ(address.limit, Limit::PersonMonth);
        EXPECT_TRUE(address.wholeAddress);
        EXPECT_EQ(address.message,
                  "People on this network have sent this month's 3 messages. More on the 1st.");
        EXPECT_EQ(address.resetsUs, At("2027-01-01T00:00:00-08:00"));
    });
}

TEST(AssistantLimitsTest, UncountingAVisitorsTurnGivesTheirMessageBack) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsVisitorUncount", [&](Transaction& transaction) {
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Visitor).dailyMessages = 1;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person visitor = AddVisitor(transaction, testDb, "1", "home");
        const TurnDecision sent =
            limits.StartTurn(transaction, Tier::Visitor, visitor.id, visitor.conversation);
        limits.FinishTurn(transaction, visitor.conversation, sent.startedUs);
        EXPECT_EQ(limits.Check(transaction, Tier::Visitor, visitor.id).limit, Limit::PersonDay);
        limits.UncountTurn(transaction, Tier::Visitor, visitor.id, sent);
        EXPECT_TRUE(limits.Check(transaction, Tier::Visitor, visitor.id).Allowed());
        // Their address got it back too: it has room for all it ever had.
        for (const char* key : {"2", "3", "4"}) {
            EXPECT_TRUE(Send(transaction, limits, Tier::Visitor,
                             AddVisitor(transaction, testDb, key, "home")).Allowed()) << key;
        }
    });
}

TEST(AssistantLimitsTest, TheVisitorsTotalRestsVisitorsOnly) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsVisitorGroup", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Visitor).groupMonthlyMessages = 2;
        AssistantLimits limits = MakeLimits(testDb, settings);
        EXPECT_TRUE(Send(transaction, limits, Tier::Visitor,
                         AddVisitor(transaction, testDb, "1", "a")).Allowed());
        EXPECT_TRUE(Send(transaction, limits, Tier::Visitor,
                         AddVisitor(transaction, testDb, "2", "b")).Allowed());

        const TurnDecision refused = Send(
            transaction, limits, Tier::Visitor, AddVisitor(transaction, testDb, "3", "c"));
        EXPECT_EQ(refused.limit, Limit::GroupMonth);
        EXPECT_THAT(refused.message, HasSubstr("visitors"));
        EXPECT_EQ(limits.CheckAddress(transaction, "never seen").limit, Limit::GroupMonth);
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, AddPerson(transaction, testDb, "a")).Allowed());
    });
}

TEST(AssistantLimitsTest, AVisitorsSecondMessageWaitsForTheFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsVisitorTurn", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        const Person visitor = AddVisitor(transaction, testDb, "1", "home");
        EXPECT_TRUE(limits.StartTurn(
            transaction, Tier::Visitor, visitor.id, visitor.conversation).Allowed());
        EXPECT_EQ(limits.Check(transaction, Tier::Visitor, visitor.id).limit, Limit::StillAnswering);
        EXPECT_TRUE(limits.Check(
            transaction, Tier::Visitor, AddVisitor(transaction, testDb, "2", "home").id).Allowed());
    });
}

// Rows anybody signed out can make, so there's an end to them.
TEST(AssistantLimitsTest, NewVisitorsAndTheirConversationsAreCappedEachDay) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsVisitorStarts", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Visitor).dailyMessages = 1;  // so 6 new visitors, and 2 conversations
        AssistantLimits limits = MakeLimits(testDb, settings);
        Person visitor;
        for (int i = 0; i < 6; ++i) {
            EXPECT_TRUE(limits.CheckNewVisitor(transaction, "home").Allowed()) << i;
            visitor = AddVisitor(transaction, testDb, std::to_string(i), "home");
        }
        EXPECT_TRUE(limits.CheckNewVisitor(transaction, "home").wholeAddress);
        EXPECT_TRUE(limits.CheckNewVisitor(transaction, "work").Allowed());

        EXPECT_TRUE(limits.CheckNewConversation(transaction, visitor.id).Allowed());
        TableHelpers::AssistantConversations(testDb.GetDatabaseHelper())
            .AddConversation(transaction, visitor.id, DbSchema::kAssistantTierVisitor, "t", "s");
        EXPECT_EQ(limits.CheckNewConversation(transaction, visitor.id).limit, Limit::PersonDay);

        // Yesterday's don't count.
        const std::string midnight = std::to_string(At("2026-12-15T00:00:00-08:00") - 1);
        transaction.RunSqlStatement("UPDATE assistant_visitors SET created_us = $1", midnight);
        transaction.RunSqlStatement("UPDATE assistant_conversations SET created_us = $1", midnight);
        EXPECT_TRUE(limits.CheckNewVisitor(transaction, "home").Allowed());
        EXPECT_TRUE(limits.CheckNewConversation(transaction, visitor.id).Allowed());
    });
}

TEST(AssistantLimitsTest, TheDailyLimitAtItsEdgeForEachGroup) {
    for (Tier tier : kTiers) {
        SCOPED_TRACE(TierName(tier));
        TestDatabaseUtil testDb;
        testDb.RunInTransaction("LimitsDaily", [&](Transaction& transaction) {
            ScopedTestClock clock(transaction, kNoon);
            AssistantSettings settings = RoomySettings();
            settings.For(tier).dailyMessages = 2;
            AssistantLimits limits = MakeLimits(testDb, settings);
            const Person person = AddPerson(transaction, testDb, "a");

            EXPECT_EQ(Send(transaction, limits, tier, person).messagesLeft, 1);
            const TurnDecision last = Send(transaction, limits, tier, person);
            EXPECT_TRUE(last.Allowed());
            EXPECT_EQ(last.messagesLeft, 0);

            const TurnDecision refused = Send(transaction, limits, tier, person);
            EXPECT_EQ(refused.limit, Limit::PersonDay);
            EXPECT_EQ(refused.message, "You've sent today's 2 messages. More tomorrow.");
            EXPECT_EQ(refused.resetsUs, At("2026-12-16T00:00:00-08:00"));

            // Somebody else's day is their own.
            EXPECT_TRUE(Send(transaction, limits, tier, AddPerson(transaction, testDb, "b")).Allowed());
        });
    }
}

TEST(AssistantLimitsTest, TheMonthlyLimitAtItsEdgeForEachGroup) {
    for (Tier tier : kTiers) {
        SCOPED_TRACE(TierName(tier));
        TestDatabaseUtil testDb;
        testDb.RunInTransaction("LimitsMonthly", [&](Transaction& transaction) {
            AssistantSettings settings = RoomySettings();
            settings.For(tier).monthlyMessages = 2;
            AssistantLimits limits = MakeLimits(testDb, settings);
            const Person person = AddPerson(transaction, testDb, "a");
            {
                ScopedTestClock clock(transaction, "2026-12-01T00:00:01-08:00");
                EXPECT_EQ(Send(transaction, limits, tier, person).messagesLeft, 1);
            }
            {
                ScopedTestClock clock(transaction, "2026-12-31T23:00:00-08:00");
                EXPECT_TRUE(Send(transaction, limits, tier, person).Allowed());

                const TurnDecision refused = Send(transaction, limits, tier, person);
                EXPECT_EQ(refused.limit, Limit::PersonMonth);
                EXPECT_EQ(refused.message, "You've sent this month's 2 messages. More on the 1st.");
                EXPECT_EQ(refused.resetsUs, At("2027-01-01T00:00:00-08:00"));
            }
            ScopedTestClock clock(transaction, "2027-01-01T00:00:01-08:00");
            EXPECT_TRUE(Send(transaction, limits, tier, person).Allowed());
        });
    }
}

TEST(AssistantLimitsTest, AGroupAtItsTotalRestsAndTheOthersCarryOn) {
    for (Tier tier : kTiers) {
        SCOPED_TRACE(TierName(tier));
        TestDatabaseUtil testDb;
        testDb.RunInTransaction("LimitsGroup", [&](Transaction& transaction) {
            ScopedTestClock clock(transaction, kNoon);
            AssistantSettings settings = RoomySettings();
            settings.For(tier).groupMonthlyMessages = 2;
            AssistantLimits limits = MakeLimits(testDb, settings);
            // Two people use it up between them.
            EXPECT_EQ(Send(transaction, limits, tier, AddPerson(transaction, testDb, "a")).messagesLeft, 1);
            EXPECT_TRUE(Send(transaction, limits, tier, AddPerson(transaction, testDb, "b")).Allowed());

            const Person third = AddPerson(transaction, testDb, "c");
            const TurnDecision refused = Send(transaction, limits, tier, third);
            EXPECT_EQ(refused.limit, Limit::GroupMonth);
            EXPECT_THAT(refused.message, HasSubstr("More on the 1st."));
            EXPECT_EQ(refused.resetsUs, At("2027-01-01T00:00:00-08:00"));

            for (Tier other : kTiers) {
                if (other != tier) {
                    EXPECT_TRUE(Send(transaction, limits, other, third).Allowed()) << TierName(other);
                }
            }

            // Raising the total wakes it.
            settings.For(tier).groupMonthlyMessages = 3;
            AssistantLimits raised = MakeLimits(testDb, settings);
            EXPECT_TRUE(Send(transaction, raised, tier, third).Allowed());
        });
    }
}

TEST(AssistantLimitsTest, AnEmptyLimitIsNoLimit) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsEmpty", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        TableHelpers::AssistantUsage many;
        many.messages = 5'000'000;
        TableHelpers::AssistantUsageMonthly(testDb.GetDatabaseHelper())
            .Add(transaction, At("2026-12-01T00:00:00Z"), DbSchema::kAssistantTierMember, many);

        EXPECT_EQ(Send(transaction, limits, Tier::Member, AddPerson(transaction, testDb, "a")).messagesLeft, 999)
            << "only the day's limit is left";
        EXPECT_THAT(Alerts(transaction, testDb), IsEmpty());
    });
}

// "More tomorrow" would be wrong for someone whose month is used up too.
TEST(AssistantLimitsTest, WhenSeveralAreReachedTheRefusalNamesTheOneThatLastsLongest) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsSeveral", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Member).dailyMessages = 1;
        settings.For(Tier::Member).monthlyMessages = 1;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person person = AddPerson(transaction, testDb, "a");
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());

        EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::PersonMonth);
    });
}

TEST(AssistantLimitsTest, TheNearestLimitSaysHowManyAreLeft) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsNearest", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        const Person person = AddPerson(transaction, testDb, "a");
        AssistantSettings settings = RoomySettings();
        const auto left = [&] {
            return MakeLimits(testDb, settings).Check(transaction, Tier::Member, person.id).messagesLeft;
        };
        settings.For(Tier::Member) = { true, 10, 6, 4 };
        EXPECT_EQ(left(), 3);
        settings.For(Tier::Member).groupMonthlyMessages = std::nullopt;
        EXPECT_EQ(left(), 5);
        settings.For(Tier::Member).monthlyMessages = std::nullopt;
        EXPECT_EQ(left(), 9);
    });
}

TEST(AssistantLimitsTest, CheckingAndBeingRefusedCountNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsNoCount", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Member).dailyMessages = 1;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person person = AddPerson(transaction, testDb, "a");
        for (int i = 0; i < 3; ++i) {
            EXPECT_TRUE(limits.Check(transaction, Tier::Member, person.id).Allowed());
        }
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
        EXPECT_FALSE(Send(transaction, limits, Tier::Member, person).Allowed());
        EXPECT_EQ(TableHelpers::AssistantUsageMonthly(testDb.GetDatabaseHelper())
                      .GetMessages(transaction, At("2026-12-01T00:00:00Z"), "member"), 1);
    });
}

// 11:30 PM on Dec 31 in Los Angeles is already Jan 1 in UTC.
TEST(AssistantLimitsTest, TheDayAndTheMonthAreTheStudiosNotUtc) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsTimeZone", [&](Transaction& transaction) {
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Member).dailyMessages = 1;
        settings.For(Tier::Staff).monthlyMessages = 1;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person member = AddPerson(transaction, testDb, "member");
        const Person staff = AddPerson(transaction, testDb, "staff");
        {
            // Before UTC's midnight.
            ScopedTestClock clock(transaction, "2026-12-31T15:00:00-08:00");
            EXPECT_TRUE(Send(transaction, limits, Tier::Member, member).Allowed());
            EXPECT_TRUE(Send(transaction, limits, Tier::Staff, staff).Allowed());
        }
        {
            // After UTC's midnight, before the studio's.
            ScopedTestClock clock(transaction, "2026-12-31T23:30:00-08:00");
            const TurnDecision day = Send(transaction, limits, Tier::Member, member);
            EXPECT_EQ(day.limit, Limit::PersonDay);
            EXPECT_EQ(day.resetsUs, At("2027-01-01T00:00:00-08:00"));
            EXPECT_EQ(Send(transaction, limits, Tier::Staff, staff).limit, Limit::PersonMonth);
        }
        ScopedTestClock clock(transaction, "2027-01-01T00:00:01-08:00");
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, member).Allowed());
        EXPECT_TRUE(Send(transaction, limits, Tier::Staff, staff).Allowed());
    });
}

// The day the clocks go forward has 23 hours.
TEST(AssistantLimitsTest, TheResetIsTheStudiosMidnightAcrossADaylightSavingChange) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsDaylightSaving", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, "2027-03-14T01:00:00-08:00");
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Member).dailyMessages = 1;
        settings.For(Tier::Staff).monthlyMessages = 1;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person person = AddPerson(transaction, testDb, "a");
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());

        EXPECT_EQ(Send(transaction, limits, Tier::Member, person).resetsUs, At("2027-03-15T00:00:00-07:00"));
        EXPECT_EQ(Send(transaction, limits, Tier::Staff, person).resetsUs, At("2027-04-01T00:00:00-07:00"));
    });
}

TEST(AssistantLimitsTest, OneTurnAtATimePerPerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsOneTurn", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        const Person person = AddPerson(transaction, testDb, "a");
        const TurnDecision first = limits.StartTurn(
            transaction, Tier::Member, person.id, person.conversation);
        ASSERT_TRUE(first.Allowed());

        const TurnDecision second = limits.StartTurn(
            transaction, Tier::Member, person.id, person.conversation);
        EXPECT_EQ(second.limit, Limit::StillAnswering);
        EXPECT_EQ(second.message, "Still answering your last message.");
        EXPECT_EQ(second.resetsUs, 0);
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, AddPerson(transaction, testDb, "b")).Allowed());

        limits.FinishTurn(transaction, person.conversation, first.startedUs);
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
    });
}

TEST(AssistantLimitsTest, AStaleTurnDoesNotBlock) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsStale", [&](Transaction& transaction) {
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        const Person person = AddPerson(transaction, testDb, "a");
        {
            ScopedTestClock clock(transaction, "2026-12-15T12:00:00-08:00");
            ASSERT_TRUE(limits.StartTurn(transaction, Tier::Member, person.id, person.conversation).Allowed());
        }
        {
            ScopedTestClock clock(transaction, "2026-12-15T12:00:30-08:00");
            EXPECT_EQ(limits.Check(transaction, Tier::Member, person.id).limit, Limit::StillAnswering);
        }
        ScopedTestClock clock(transaction, "2026-12-15T12:01:30-08:00");
        EXPECT_TRUE(limits.StartTurn(transaction, Tier::Member, person.id, person.conversation).Allowed());
    });
}

TEST(AssistantLimitsTest, TheBudgetWarnsOnceAt80PercentAndRestsAt100UntilItIsRaised) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsBudget", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person person = AddPerson(transaction, testDb, "a");

        Spend(transaction, limits, person, 1999);
        EXPECT_THAT(Alerts(transaction, testDb), IsEmpty());
        Spend(transaction, limits, person, 1, Tier::Staff);  // the budget is everyone's
        const std::string at80 =
            "Helpdesk: 80 percent of this month's budget of 25.00 USD is used. "
            "When it runs out, the helpdesk rests until January 1, 2027.";
        EXPECT_THAT(Alerts(transaction, testDb), ElementsAre(at80));
        Spend(transaction, limits, person, 499);
        EXPECT_THAT(Alerts(transaction, testDb), ElementsAre(at80)) << "sent once";
        EXPECT_TRUE(Send(transaction, limits, Tier::Admin, person).Allowed());

        Spend(transaction, limits, person, 1);
        Spend(transaction, limits, person, 1);
        const std::string at100 =
            "Helpdesk: this month's budget of 25.00 USD is used up. It rests for "
            "everyone until January 1, 2027. Raise the budget to wake it now.";
        EXPECT_THAT(Alerts(transaction, testDb), ElementsAre(at80, at100));
        for (Tier tier : kTiers) {
            const TurnDecision refused = Send(transaction, limits, tier, person);
            EXPECT_EQ(refused.limit, Limit::Budget) << TierName(tier);
            EXPECT_EQ(refused.resetsUs, At("2027-01-01T00:00:00-08:00"));
        }

        // Raised: it wakes, and warns about the new amount when it gets there.
        settings.monthlyBudgetCents = 3000;
        AssistantLimits raised = MakeLimits(testDb, settings);
        EXPECT_TRUE(Send(transaction, raised, Tier::Member, person).Allowed());
        Spend(transaction, raised, person, 1);
        const std::vector<std::string> alerts = Alerts(transaction, testDb);
        ASSERT_EQ(alerts.size(), 3u);
        EXPECT_THAT(alerts[2], HasSubstr("80 percent of this month's budget of 30.00 USD"));
    });
}

TEST(AssistantLimitsTest, TheBudgetStartsAgainOnThe1st) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsBudgetMonth", [&](Transaction& transaction) {
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        const Person person = AddPerson(transaction, testDb, "a");
        {
            ScopedTestClock clock(transaction, "2026-12-31T23:30:00-08:00");
            Spend(transaction, limits, person, 2500);
            EXPECT_EQ(limits.Check(transaction, Tier::Member, person.id).limit, Limit::Budget);
            EXPECT_EQ(Alerts(transaction, testDb).size(), 1u) << "a jump past both sends only the second";
        }
        ScopedTestClock clock(transaction, "2027-01-01T00:00:01-08:00");
        EXPECT_TRUE(limits.Check(transaction, Tier::Member, person.id).Allowed());
        Spend(transaction, limits, person, 2000);
        EXPECT_EQ(Alerts(transaction, testDb).size(), 2u) << "a new month's alerts are new";
    });
}

TEST(AssistantLimitsTest, ABudgetOfNothingRestsAndHasNothingToWarnAbout) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsBudgetZero", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.monthlyBudgetCents = 0;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person person = AddPerson(transaction, testDb, "a");
        EXPECT_EQ(Send(transaction, limits, Tier::Admin, person).limit, Limit::Budget);
        Spend(transaction, limits, person, 1);
        EXPECT_THAT(Alerts(transaction, testDb), IsEmpty());
    });
}

TEST(AssistantLimitsTest, EachGroupTotalWarnsOnceAt80And100Percent) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsGroupAlerts", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        settings.For(Tier::Member).groupMonthlyMessages = 10;
        settings.For(Tier::Staff).groupMonthlyMessages = 10;
        AssistantLimits limits = MakeLimits(testDb, settings);
        const Person person = AddPerson(transaction, testDb, "a");
        const std::string at80 =
            "Helpdesk: members have sent 80 percent of this month's 10 messages. "
            "When they reach it, it rests for them until January 1, 2027.";
        const std::string at100 =
            "Helpdesk: members have sent this month's 10 messages. It rests for them "
            "until January 1, 2027; everyone else can carry on. Raise their total to wake it now.";
        for (int sent = 1; sent <= 12; ++sent) {
            Send(transaction, limits, Tier::Member, person);
            const std::vector<std::string> alerts = Alerts(transaction, testDb);
            if (sent < 8) {
                EXPECT_THAT(alerts, IsEmpty()) << sent;
            } else if (sent < 10) {
                EXPECT_THAT(alerts, ElementsAre(at80)) << sent;
            } else {
                EXPECT_THAT(alerts, ElementsAre(at80, at100)) << sent;
            }
        }
        for (int sent = 1; sent <= 8; ++sent) {
            Send(transaction, limits, Tier::Staff, person);
        }
        const std::vector<std::string> alerts = Alerts(transaction, testDb);
        ASSERT_EQ(alerts.size(), 3u) << "each group's alerts are its own";
        EXPECT_THAT(alerts[2], HasSubstr("staff have sent 80 percent"));
    });
}

// Every turn is refused from then on, so the refusal is the only chance to say so.
TEST(AssistantLimitsTest, AGroupTotalSetBelowWhatTheMonthHasUsedTellsTheAdminsOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsGroupLowered", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        const Person person = AddPerson(transaction, testDb, "a");
        AssistantLimits noTotal = MakeLimits(testDb, settings);
        for (int i = 0; i < 5; ++i) {
            ASSERT_TRUE(Send(transaction, noTotal, Tier::Member, person).Allowed());
        }
        ASSERT_THAT(Alerts(transaction, testDb), IsEmpty());

        settings.For(Tier::Member).groupMonthlyMessages = 4;
        AssistantLimits lowered = MakeLimits(testDb, settings);
        EXPECT_EQ(lowered.Check(transaction, Tier::Member, person.id).limit, Limit::GroupMonth);
        EXPECT_THAT(Alerts(transaction, testDb), IsEmpty()) << "looking changes nothing";
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(Send(transaction, lowered, Tier::Member, person).limit, Limit::GroupMonth);
            EXPECT_THAT(Alerts(transaction, testDb), ElementsAre(
                "Helpdesk: members have sent this month's 4 messages. It rests for them "
                "until January 1, 2027; everyone else can carry on. Raise their total to wake it now."));
        }
        EXPECT_EQ(TableHelpers::AssistantUsageMonthly(testDb.GetDatabaseHelper())
                      .GetMessages(transaction, At("2026-12-01T00:00:00Z"), "member"), 5)
            << "a refusal still counts nothing";
    });
}

TEST(AssistantLimitsTest, ABudgetLoweredBelowWhatTheMonthHasSpentTellsTheAdminsOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsBudgetLowered", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        const Person person = AddPerson(transaction, testDb, "a");
        AssistantLimits before = MakeLimits(testDb, settings);
        Spend(transaction, before, person, 1900);
        ASSERT_THAT(Alerts(transaction, testDb), IsEmpty());

        settings.monthlyBudgetCents = 1500;
        AssistantLimits lowered = MakeLimits(testDb, settings);
        // Visitors come first: they have sent nothing this month.
        for (Tier tier : kTiers) {
            EXPECT_EQ(Send(transaction, lowered, tier, person).limit, Limit::Budget) << TierName(tier);
            EXPECT_THAT(Alerts(transaction, testDb), ElementsAre(
                "Helpdesk: this month's budget of 15.00 USD is used up. It rests for "
                "everyone until January 1, 2027. Raise the budget to wake it now.")) << TierName(tier);
        }
    });
}

// The refusal names the budget, but the group's total is used up as well, and
// raising the budget alone wouldn't wake it for them.
TEST(AssistantLimitsTest, ABudgetAndAGroupTotalBothSetBelowWhatIsUsedEachTellTheAdmins) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsBothLowered", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        const Person person = AddPerson(transaction, testDb, "a");
        AssistantLimits before = MakeLimits(testDb, settings);
        Send(transaction, before, Tier::Member, person);
        Send(transaction, before, Tier::Member, person);
        Spend(transaction, before, person, 1900);

        settings.monthlyBudgetCents = 1500;
        settings.For(Tier::Member).groupMonthlyMessages = 2;
        AssistantLimits lowered = MakeLimits(testDb, settings);
        EXPECT_EQ(Send(transaction, lowered, Tier::Member, person).limit, Limit::Budget);

        EXPECT_THAT(Alerts(transaction, testDb), UnorderedElementsAre(
            HasSubstr("budget of 15.00 USD is used up"),
            HasSubstr("members have sent this month's 2 messages")));
    });
}

TEST(AssistantLimitsTest, AMessageTurnedAwayBeforeItsTurnTellsTheAdminsOnceAndCountsNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsCheckMessage", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        AssistantSettings settings = RoomySettings();
        const Person person = AddPerson(transaction, testDb, "a");
        AssistantLimits before = MakeLimits(testDb, settings);
        Send(transaction, before, Tier::Member, person);
        Send(transaction, before, Tier::Member, person);
        Spend(transaction, before, person, 1900);
        const TurnDecision allowed = before.CheckMessage(transaction, Tier::Member, person.id);
        EXPECT_TRUE(allowed.Allowed());
        EXPECT_EQ(allowed.messagesLeft, 997);
        EXPECT_THAT(Alerts(transaction, testDb), IsEmpty());

        settings.monthlyBudgetCents = 1500;
        AssistantLimits lessBudget = MakeLimits(testDb, settings);
        for (int i = 0; i < 2; ++i) {
            EXPECT_EQ(lessBudget.CheckMessage(transaction, Tier::Member, person.id).limit, Limit::Budget);
            EXPECT_THAT(Alerts(transaction, testDb),
                ElementsAre(HasSubstr("budget of 15.00 USD is used up")));
        }

        settings.monthlyBudgetCents = 2500;
        settings.For(Tier::Member).groupMonthlyMessages = 2;
        AssistantLimits lessForMembers = MakeLimits(testDb, settings);
        for (int i = 0; i < 2; ++i) {
            EXPECT_EQ(lessForMembers.CheckMessage(transaction, Tier::Member, person.id).limit,
                Limit::GroupMonth);
            EXPECT_THAT(Alerts(transaction, testDb), UnorderedElementsAre(
                HasSubstr("budget of 15.00 USD is used up"),
                HasSubstr("members have sent this month's 2 messages")));
        }
        EXPECT_EQ(TableHelpers::AssistantUsageMonthly(testDb.GetDatabaseHelper())
                      .GetMessages(transaction, At("2026-12-01T00:00:00Z"), "member"), 2);
    });
}

TEST(AssistantLimitsTest, AModelCallIsAddedToTheConversationAndTheMonth) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsModelCall", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        DatabaseHelper db = testDb.GetDatabaseHelper();
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        const Person person = AddPerson(transaction, testDb, "a");
        const Claude::Usage usage{ 1, 2, 3, 4, 5 };

        limits.RecordConversation(transaction, Tier::Staff);
        limits.RecordModelCall(transaction, Tier::Staff, person.conversation, usage, 60, true);
        limits.RecordModelCall(transaction, Tier::Staff, person.conversation, usage, 7, false);

        const KeyValueTable month = TableHelpers::AssistantUsageMonthly(db)
            .GetMonth(transaction, At("2026-12-01T00:00:00Z"), "staff");
        ASSERT_FALSE(month.empty());
        const auto of = [&](std::string_view column) { return month.at(std::string(column)); };
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyConversations), "1");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyMessages), "0");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyInputTokens), "2");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyOutputTokens), "4");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyCacheReadTokens), "6");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyCacheWrite5mTokens), "8");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyCacheWrite1hTokens), "10");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyCostMicros), "67");
        EXPECT_EQ(of(DbSchema::kAssistantUsageMonthlyRefusals), "1");

        const KeyValueTable conversation =
            TableHelpers::AssistantConversations(db).GetConversation(transaction, person.conversation);
        EXPECT_EQ(conversation.at(std::string(DbSchema::kAssistantConversationsCostMicros)), "67");
        EXPECT_EQ(conversation.at(std::string(DbSchema::kAssistantConversationsLargestPromptTokens)), "13");
    });
}

TEST(AssistantLimitsTest, AToolCallIsCountedInTheStudiosMonth) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsToolCall", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, "2026-12-31T23:30:00-08:00");
        MakeLimits(testDb, RoomySettings()).RecordToolCall(transaction, "page_open", true);

        const KeyValueTableArray rows = TableHelpers::AssistantToolUsageMonthly(testDb.GetDatabaseHelper())
            .GetMonth(transaction, At("2026-12-01T00:00:00Z"));
        ASSERT_EQ(rows.size(), 1u);
        EXPECT_EQ(rows[0].at(std::string(DbSchema::kAssistantToolUsageMonthlyRefusals)), "1");
    });
}

// Of two messages at the same moment, the second waits for the first's count.
// The lock is what makes it wait.
TEST(AssistantLimitsTest, AStartingTurnHoldsTheStudiosLock) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsLock", [&](Transaction& transaction) {
        AssistantLimits limits = MakeLimits(testDb, RoomySettings());
        const Person person = AddPerson(transaction, testDb, "a");
        // Asked from a second connection, the way a simultaneous request is.
        pqxx::connection other(testDb.GetDatabaseHelper().GetConnection().connection_string());
        const auto isFree = [&other] {
            pqxx::work work(other);
            return work.query_value<bool>(
                "SELECT pg_try_advisory_xact_lock(hashtextextended('assistant_limits', 0))");
        };
        limits.Check(transaction, Tier::Member, person.id);
        EXPECT_TRUE(isFree()) << "looking takes no lock";
        limits.StartTurn(transaction, Tier::Member, person.id, person.conversation);
        EXPECT_FALSE(isFree());
    });
}

TEST(AssistantLimitsTest, TheStudiosLockCanBeTakenFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LimitsLockFirst", [&](Transaction& transaction) {
        AssistantLimits::LockStudio(transaction);
        pqxx::connection other(testDb.GetDatabaseHelper().GetConnection().connection_string());
        pqxx::work work(other);
        EXPECT_FALSE(work.query_value<bool>(
            "SELECT pg_try_advisory_xact_lock(hashtextextended('assistant_limits', 0))"));
    });
}

// ---- The allowance (Phase 11). A dollar a message keeps the numbers small. ----

// What the plan includes, the price of more and the most to charge for it.
void SetAllowance(Transaction& transaction, TestDatabaseUtil& testDb, const AllowanceSettings& allowance) {
    const auto secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
    secrets->AddSecret(transaction, Secrets::kAssistantIncludedMessages,
        std::to_string(allowance.includedMessages));
    secrets->AddSecret(transaction, Secrets::kAssistantExtraMessagePriceCentsPerThousand,
        std::to_string(allowance.extraPriceCentsPerThousand));
    secrets->AddSecret(transaction, Secrets::kAssistantExtraChargeLimitCents,
        std::to_string(allowance.extraChargeLimitCents));
}

// Limits as an endpoint makes them, from the settings as they are now.
AssistantLimits AllowanceLimits(Transaction& transaction, TestDatabaseUtil& testDb) {
    AssistantSettings settings = RoomySettings();
    settings.allowance = LoadAllowanceSettings(
        transaction, *Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
    return MakeLimits(testDb, settings);
}

constexpr const char* kDecember = "2026-12-01T00:00:00-08:00";
constexpr const char* kJanuary = "2027-01-01T00:00:00-08:00";

ExtraMonth Extra(Transaction& transaction, TestDatabaseUtil& testDb, const char* monthsFirst) {
    return ExtraUsage::Load(transaction, *Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()))
        .Get(DateTimeUtil::LocalDateTokenUs(At(monthsFirst), kPacific));
}

TEST(AssistantLimitsTest, WithoutTheStudiosSecretsThereAreNoLimitsToMake) {
    TestDatabaseUtil testDb;
    EXPECT_THROW(AssistantLimits(testDb.GetDatabaseHelper(), RoomySettings(), kPacific, nullptr),
        std::invalid_argument);
}

TEST(AssistantLimitsTest, WithAnAllowanceItRestsAtItPlusWhatTheLimitBuysAndNotBefore) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceEdge", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {2, 100'000, 250});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person a = AddPerson(transaction, testDb, "a");
        const Person b = AddPerson(transaction, testDb, "b");
        // Two included, and two of the 2.5 that 2.50 USD would buy, whoever sends
        // them and from whichever group.
        EXPECT_EQ(Send(transaction, limits, Tier::Member, a).messagesLeft, 3);
        EXPECT_EQ(Send(transaction, limits, Tier::Staff, b).messagesLeft, 2);
        EXPECT_EQ(Extra(transaction, testDb, kDecember).messages, 0);
        EXPECT_EQ(Send(transaction, limits, Tier::Member, a).messagesLeft, 1);
        EXPECT_EQ(limits.Check(transaction, Tier::Admin, b.id).messagesLeft, 0);
        EXPECT_EQ(Send(transaction, limits, Tier::Admin, b).messagesLeft, 0);

        const TurnDecision refused = Send(transaction, limits, Tier::Admin, a);
        EXPECT_EQ(refused.limit, Limit::Allowance);
        EXPECT_EQ(refused.message, "The helpdesk is resting for the rest of the month. More on the 1st.");
        EXPECT_EQ(refused.resetsUs, At(kJanuary));
        EXPECT_EQ(limits.CheckMessage(transaction, Tier::Member, b.id).limit, Limit::Allowance);

        const ExtraMonth extra = Extra(transaction, testDb, kDecember);
        EXPECT_EQ(extra.messages, 2) << "a refused message isn't counted";
        EXPECT_EQ(extra.ChargeCents(), 200);
    });
}

TEST(AssistantLimitsTest, WithNoAllowanceOnlyTheBudgetApplies) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceNone", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {0, 100'000, 100});
        // Not so much as read.
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper())
            ->AddSecret(transaction, Secrets::kAssistantExtraUsage, "unreadable");
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        for (int i = 0; i < 5; ++i) {
            EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
        }
        Spend(transaction, limits, person, 2500);
        EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Budget);
    });
}

TEST(AssistantLimitsTest, TheChargeNeverPassesTheLimitWhateverThePriceBecomes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowancePrices", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        constexpr int64_t kLimitCents = 500;
        SetAllowance(transaction, testDb, {1, 45'678, kLimitCents});
        // The same limits throughout, so each price is newer than the one they
        // were made with, as for a turn that waited while it changed.
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        ASSERT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());

        int64_t expected = 0;
        for (const int64_t price : {45'678, 100'000, 33'333}) {
            SetAllowance(transaction, testDb, {1, price, kLimitCents});
            EXPECT_EQ(Extra(transaction, testDb, kDecember).chargeMillicents, expected)
                << "a new price changes nothing already used";
            for (int i = 0; i < 2; ++i) {
                ASSERT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed()) << price;
                expected += price;
                EXPECT_EQ(Extra(transaction, testDb, kDecember).chargeMillicents, expected);
            }
        }
        for (const int64_t price : {100'000, 50'000, 7'001}) {
            SetAllowance(transaction, testDb, {1, price, kLimitCents});
            TurnDecision decision;
            while ((decision = Send(transaction, limits, Tier::Member, person)).Allowed()) {
                expected += price;
            }
            EXPECT_EQ(decision.limit, Limit::Allowance);
            EXPECT_EQ(Extra(transaction, testDb, kDecember).chargeMillicents, expected);
            EXPECT_LE(expected, kLimitCents * kMillicentsPerCent);
            EXPECT_GT(expected + price, kLimitCents * kMillicentsPerCent) << "and not before";
        }
    });
}

TEST(AssistantLimitsTest, ALimitLoweredWhileATurnWaitedIsTheOneItMeets) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceStale", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {1, 100'000, 500});
        AssistantLimits waiting = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        ASSERT_TRUE(Send(transaction, waiting, Tier::Member, person).Allowed());
        AssistantLimits admins = AllowanceLimits(transaction, testDb);
        ASSERT_FALSE(admins.ChangeExtraChargeLimit(transaction, 0, {person.id, "", ""}).Refused());
        EXPECT_EQ(Send(transaction, waiting, Tier::Member, person).limit, Limit::Allowance);
        EXPECT_EQ(Extra(transaction, testDb, kDecember).messages, 0);
    });
}

TEST(AssistantLimitsTest, AMessageTakenBackIsNobodysAndIsntCharged) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceUncount", [&](Transaction& transaction) {
        SetAllowance(transaction, testDb, {1, 100'000, 100});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        TurnDecision extra;
        {
            ScopedTestClock clock(transaction, "2026-12-31T23:59:00-08:00");
            const TurnDecision included = Send(transaction, limits, Tier::Member, person);
            EXPECT_EQ(included.extraMillicents, 0);
            limits.UncountTurn(transaction, Tier::Member, person.id, included);
            EXPECT_EQ(limits.Check(transaction, Tier::Member, person.id).messagesLeft, 1);
            EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
            extra = Send(transaction, limits, Tier::Member, person);
            EXPECT_EQ(extra.extraMillicents, 100'000);
            EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Allowance);
        }
        {
            // The answer failed after midnight: December is the one that gets it back.
            ScopedTestClock clock(transaction, "2027-01-01T00:00:10-08:00");
            limits.UncountTurn(transaction, Tier::Member, person.id, extra);
            EXPECT_EQ(limits.Check(transaction, Tier::Member, person.id).messagesLeft, 1);
        }
        EXPECT_EQ(Extra(transaction, testDb, kDecember).messages, 0);
        EXPECT_EQ(Extra(transaction, testDb, kDecember).chargeMillicents, 0);
        EXPECT_EQ(Extra(transaction, testDb, kJanuary).messages, 0);
        ScopedTestClock clock(transaction, "2026-12-31T23:59:30-08:00");
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
    });
}

TEST(AssistantLimitsTest, TheAllowancesMonthIsTheStudios) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceMonth", [&](Transaction& transaction) {
        SetAllowance(transaction, testDb, {1, 100'000, 100});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        {
            // January already, in UTC.
            ScopedTestClock clock(transaction, "2026-12-31T23:30:00-08:00");
            Send(transaction, limits, Tier::Member, person);
            Send(transaction, limits, Tier::Member, person);
            EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Allowance);
        }
        ScopedTestClock clock(transaction, "2027-01-01T00:00:01-08:00");
        const TurnDecision first = Send(transaction, limits, Tier::Member, person);
        EXPECT_TRUE(first.Allowed());
        EXPECT_EQ(first.extraMillicents, 0) << "the allowance starts again";
        EXPECT_EQ(Extra(transaction, testDb, kDecember).messages, 1) << "kept, for the bill";
        EXPECT_EQ(Extra(transaction, testDb, kJanuary).messages, 0);
    });
}

TEST(AssistantLimitsTest, RaisingTheLimitWakesItAndEachChangeIsRecorded) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceRaise", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {1, 100'000, 0});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        Send(transaction, limits, Tier::Member, person);
        ASSERT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Allowance);

        const ChangedBy admin{person.id, "10.1.2.3", "a browser"};
        const ExtraChargeLimitChange change = limits.ChangeExtraChargeLimit(transaction, 200, admin);
        EXPECT_EQ(change.outcome, ExtraChargeLimitChange::Outcome::Changed);
        EXPECT_EQ(change.fromCents, 0);
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());

        EXPECT_EQ(limits.ChangeExtraChargeLimit(transaction, 200, admin).outcome,
            ExtraChargeLimitChange::Outcome::Same);
        const KeyValueTableArray events = TableHelpers::AuthEvents(testDb.GetDatabaseHelper())
            .RecentByPersonAndKind(transaction, person.id,
                DbSchema::kAuthEventsKindAssistantExtraChargeLimitChanged, 3'600'000'000LL);
        ASSERT_EQ(events.size(), 1u) << "saving the same limit isn't a change";
        EXPECT_EQ(events[0].at("ip"), "10.1.2.3");
        EXPECT_EQ(events[0].at("user_agent"), "a browser");
        const Json::Value detail = Json::Value::FromText(events[0].at("detail_json"));
        EXPECT_EQ(detail["from_cents"].Get<int64_t>(), 0);
        EXPECT_EQ(detail["to_cents"].Get<int64_t>(), 200);
    });
}

TEST(AssistantLimitsTest, TheLimitCantGoBelowWhatTheMonthHasCost) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceLower", [&](Transaction& transaction) {
        using Outcome = ExtraChargeLimitChange::Outcome;
        const Person person = AddPerson(transaction, testDb, "a");
        const ChangedBy admin{person.id, "", ""};
        {
            ScopedTestClock clock(transaction, kNoon);
            SetAllowance(transaction, testDb, {1, 100'000, 2000});
            AssistantLimits limits = AllowanceLimits(transaction, testDb);
            for (int i = 0; i < 13; ++i) Send(transaction, limits, Tier::Member, person);

            const ExtraChargeLimitChange below = limits.ChangeExtraChargeLimit(transaction, 1199, admin);
            EXPECT_EQ(below.outcome, Outcome::BelowUsed);
            EXPECT_EQ(below.problem, "You've used 12.00 USD of extra messages this month, so the "
                                     "limit can't go below that until the 1st.");
            EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed()) << "it stays as it was";
            EXPECT_EQ(limits.ChangeExtraChargeLimit(transaction, 1300, admin).outcome, Outcome::Changed);
            EXPECT_EQ(limits.ChangeExtraChargeLimit(transaction, -1, admin).outcome, Outcome::NotALimit);
            EXPECT_EQ(limits.ChangeExtraChargeLimit(transaction, 100'001, admin).outcome,
                Outcome::NotALimit);

            // Part of a cent is rounded up, to an amount the limit can be.
            SetAllowance(transaction, testDb, {1, 400, 2000});
            Send(transaction, limits, Tier::Member, person);
            EXPECT_THAT(limits.ChangeExtraChargeLimit(transaction, 1300, admin).problem,
                HasSubstr("13.01 USD"));
            EXPECT_FALSE(limits.ChangeExtraChargeLimit(transaction, 1301, admin).Refused());
        }
        ScopedTestClock clock(transaction, "2027-01-01T00:00:01-08:00");
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        EXPECT_FALSE(limits.ChangeExtraChargeLimit(transaction, 0, admin).Refused());

        SetAllowance(transaction, testDb, {0, 400, 0});
        const ExtraChargeLimitChange none = limits.ChangeExtraChargeLimit(transaction, 100, admin);
        EXPECT_EQ(none.outcome, Outcome::NoAllowance);
        EXPECT_TRUE(none.Refused());
    });
}

TEST(AssistantLimitsTest, TheAllowanceAndTheLimitWarnOnceEachAt80And100Percent) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceAlerts", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {5, 100'000, 500});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        const auto send = [&](int times) {
            for (int i = 0; i < times; ++i) Send(transaction, limits, Tier::Member, person);
            return Alerts(transaction, testDb);
        };
        EXPECT_THAT(send(3), IsEmpty());
        EXPECT_THAT(send(1), ElementsAre(
            "Helpdesk: 80 percent of the 5 messages your plan includes this month are used. After "
            "them, extra messages cost 1,000.00 USD per 1,000, up to your limit of 5.00 USD a month."));
        EXPECT_THAT(send(1), UnorderedElementsAre(HasSubstr("80 percent"),
            "Helpdesk: the 5 messages your plan includes this month are used. Extra messages now "
            "cost 1,000.00 USD per 1,000, up to your limit of 5.00 USD a month."));
        EXPECT_EQ(send(3).size(), 2u);
        EXPECT_THAT(send(1), Contains(
            "Helpdesk: extra messages have used 80 percent of your limit of 5.00 USD for this month. "
            "When they reach it, it rests for everyone until January 1, 2027."));
        EXPECT_THAT(send(1), Contains(
            "Helpdesk: extra messages have reached your limit of 5.00 USD for this month. It rests "
            "for everyone until January 1, 2027. Raise the limit to wake it now."));
        EXPECT_EQ(send(4).size(), 4u) << "once each, refusals included";

        // A raised limit warns again.
        limits.ChangeExtraChargeLimit(transaction, 1000, {person.id, "", ""});
        EXPECT_EQ(send(2).size(), 4u);
        EXPECT_EQ(send(1).size(), 5u);
        EXPECT_EQ(send(9).size(), 6u);
    });
}

TEST(AssistantLimitsTest, WithNoLimitTheAlertsSayItRestsAndHowToKeepItAwake) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceAlertsNoLimit", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {5, 400, 0});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        for (int i = 0; i < 5; ++i) {
            EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
        }
        EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Allowance);
        EXPECT_THAT(Alerts(transaction, testDb), UnorderedElementsAre(
            "Helpdesk: 80 percent of the 5 messages your plan includes this month are used. After "
            "them, it rests for everyone until January 1, 2027. To keep it awake, set the most "
            "you'll pay for extra messages.",
            "Helpdesk: the 5 messages your plan includes this month are used. It rests for everyone "
            "until January 1, 2027. To wake it now, set the most you'll pay for extra messages."));
    });
}

TEST(AssistantLimitsTest, WithTheLimitUsedUpARaisedAllowancesAlertsSayItRests) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceAlertsRaised", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        SetAllowance(transaction, testDb, {2, 100'000, 100});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        const auto send = [&](int times) {
            for (int i = 0; i < times; ++i) {
                EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
            }
        };
        // Two included, and the one extra message the limit buys.
        send(3);
        SetAllowance(transaction, testDb, {4, 100'000, 100});
        send(2);
        EXPECT_THAT(Alerts(transaction, testDb), Contains(
            "Helpdesk: the 4 messages your plan includes this month are used. It rests for everyone "
            "until January 1, 2027. To wake it now, raise your limit of 1.00 USD a month for extra "
            "messages."));
        EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Allowance);

        SetAllowance(transaction, testDb, {10, 100'000, 100});
        send(4);
        EXPECT_THAT(Alerts(transaction, testDb), Contains(
            "Helpdesk: 80 percent of the 10 messages your plan includes this month are used. After "
            "them, it rests for everyone until January 1, 2027. To keep it awake, raise your limit "
            "of 1.00 USD a month for extra messages."));
    });
}

TEST(AssistantLimitsTest, WithAnAllowanceTheBudgetIsASafetyNetTheStudioIsntShown) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowanceNet", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kNoon);
        // 100 messages and 10 more at the most: 1.10 USD, whatever the studio's
        // own budget of 25.00 says.
        SetAllowance(transaction, testDb, {100, 100'000, 1000});
        AssistantLimits limits = AllowanceLimits(transaction, testDb);
        const Person person = AddPerson(transaction, testDb, "a");
        Spend(transaction, limits, person, 109);
        EXPECT_THAT(Alerts(transaction, testDb), IsEmpty()) << "80 percent of it is ours to know";
        EXPECT_TRUE(Send(transaction, limits, Tier::Member, person).Allowed());
        Spend(transaction, limits, person, 1);
        EXPECT_EQ(Send(transaction, limits, Tier::Member, person).limit, Limit::Budget);
        Send(transaction, limits, Tier::Member, person);
        EXPECT_THAT(Alerts(transaction, testDb), ElementsAre(
            "Helpdesk: something is wrong with it, so it rests for everyone until January 1, 2027. "
            "You aren't charged for this. Ask the platform team to look into it."));
    });
}

// Two people's turns on two connections, both told there's one message left. On
// a database of its own, made fresh for each run, as what they do is committed.
TEST(AssistantLimitsTest, OfTwoTurnsAtOnceWithOneMessageLeftOneIsAnswered) {
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper database =
        support.EnsureNamedDatabase("test_honuware_allowance", support.GetDatabaseInfo());
    const TransactionProviderPtr pool = MakePooledTransactionProvider(database.GetDatabaseName(), 2);
    const Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(database);
    std::vector<Person> people(2);
    pool->RunInTransaction([&](Transaction& transaction) {
        secrets->AddSecret(transaction, Secrets::kAssistantIncludedMessages, "1");
        secrets->AddSecret(
            transaction, Secrets::kAssistantExtraMessagePriceCentsPerThousand, "100000");
        for (size_t i = 0; i < people.size(); ++i) {
            people[i].id = std::stoll(transaction.RunSqlStatementReturningOneValue(
                "INSERT INTO people (email, first_name, last_name, password_hash) VALUES ('at_once_"
                + std::to_string(i) + "@example.com', 'A', 'Test', 'h') RETURNING id"));
            people[i].conversation = TableHelpers::AssistantConversations(database)
                .AddConversation(transaction, people[i].id, DbSchema::kAssistantTierMember, "t", "s");
        }
    });

    // First for the last included message, then for the only one the limit buys.
    int64_t answered = 0;
    for (const int64_t limitCents : {0, 100}) {
        SCOPED_TRACE(limitCents);
        AssistantSettings settings = RoomySettings();
        settings.allowance = {1, 100'000, limitCents};
        pool->RunInTransaction([&](Transaction& transaction) {
            secrets->AddSecret(transaction, Secrets::kAssistantExtraChargeLimitCents,
                std::to_string(limitCents));
        });

        std::atomic<int> looked{0};
        std::vector<TurnDecision> decisions(2);
        std::vector<std::string> errors(2);
        std::vector<std::thread> threads;
        for (size_t i = 0; i < 2; ++i) {
            threads.emplace_back([&, i] {
                try {
                    pool->RunInTransaction([&](Transaction& transaction) {
                        AssistantLimits limits(database, settings, kPacific, secrets);
                        const TurnDecision before =
                            limits.Check(transaction, Tier::Member, people[i].id);
                        if (!before.Allowed() || before.messagesLeft != 0) errors[i] = "not the last";
                        looked.fetch_add(1);
                        const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        while (looked.load() < 2 && std::chrono::steady_clock::now() < giveUp) {
                            std::this_thread::yield();
                        }
                        decisions[i] = Send(transaction, limits, Tier::Member, people[i]);
                    });
                } catch (const std::exception& e) {
                    errors[i] = e.what();
                }
            });
        }
        for (std::thread& thread : threads) thread.join();
        EXPECT_THAT(errors, ElementsAre("", ""));
        EXPECT_EQ(looked.load(), 2);
        EXPECT_NE(decisions[0].Allowed(), decisions[1].Allowed());
        EXPECT_EQ((decisions[0].Allowed() ? decisions[1] : decisions[0]).limit, Limit::Allowance);
        ++answered;
        pool->RunInTransaction([&](Transaction& transaction) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                          "SELECT SUM(messages) FROM assistant_usage_monthly"),
                std::to_string(answered));
        });
    }
}

}  // namespace
}  // namespace Assistant
