#include "sql_util/table_helpers/live_signals.h"

#include <optional>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace TableHelpers {
namespace {

using namespace LiveTest;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr int64_t kTenMinutes = 600LL * 1000000;

struct Mailbox {
    LiveSignals signals;
    int64_t session = 0;
    int64_t ana = 0;
    int64_t bo = 0;

    Mailbox(Transaction& transaction, TestDatabaseUtil& testDb) : signals(testDb.GetDatabaseHelper()) {
        session = AddSession(transaction, testDb, "One");
        ana = AddParticipant(transaction, testDb, session,
            AddPerson(transaction, testDb, "ana@example.com"), "on_stage");
        bo = AddParticipant(transaction, testDb, session,
            AddPerson(transaction, testDb, "bo@example.com"), "on_stage");
    }

    int64_t Add(Transaction& transaction, int64_t participant, const std::string& from,
        const std::string& to, const std::string& body) {
        return signals.AddSignal(transaction, {
            { "live_session_id", std::to_string(session) },
            { "participant_id", std::to_string(participant) },
            { "sender", from }, { "recipient", to }, { "kind", "candidate" }, { "body", body } });
    }

    std::vector<std::string> Bodies(Transaction& transaction, std::optional<int64_t> participant,
        const std::string& to, int64_t after = 0, int64_t limit = 100) {
        std::vector<std::string> bodies;
        for (const KeyValueTable& row : signals.ListAfter(
                 transaction, session, participant, to, after, kTenMinutes, limit)) {
            bodies.push_back(row.at("body"));
        }
        return bodies;
    }
};

TEST(LiveSignalsTableTest, ListsWhatCameAfterForOneRecipient) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalsList", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        const int64_t first = box.Add(transaction, box.ana, "guest", "host", "a1");
        box.Add(transaction, box.bo, "guest", "host", "b1");
        box.Add(transaction, box.ana, "guest", "host", "a2");
        box.Add(transaction, box.ana, "host", "guest", "to ana");
        box.Add(transaction, box.ana, "guest", "view", "to the view");
        EXPECT_THAT(box.Bodies(transaction, std::nullopt, "host"), ElementsAre("a1", "b1", "a2"));
        EXPECT_THAT(box.Bodies(transaction, std::nullopt, "host", first), ElementsAre("b1", "a2"));
        EXPECT_THAT(box.Bodies(transaction, std::nullopt, "host", 0, 2), ElementsAre("a1", "b1"));
        EXPECT_THAT(box.Bodies(transaction, box.ana, "host"), ElementsAre("a1", "a2"));
        EXPECT_THAT(box.Bodies(transaction, box.ana, "guest"), ElementsAre("to ana"));
        EXPECT_THAT(box.Bodies(transaction, box.bo, "guest"), IsEmpty());
        EXPECT_THAT(box.Bodies(transaction, box.ana, "view"), ElementsAre("to the view"));
        EXPECT_EQ(box.signals.CountForParticipant(transaction, box.ana), 4);
    });
}

TEST(LiveSignalsTableTest, Deletes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalsDelete", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        box.Add(transaction, box.ana, "guest", "host", "a");
        box.Add(transaction, box.ana, "host", "guest", "b");
        box.Add(transaction, box.ana, "guest", "view", "c");
        box.Add(transaction, box.bo, "guest", "host", "d");
        box.signals.DeleteBetween(transaction, box.ana, "host", "guest");
        EXPECT_THAT(box.Bodies(transaction, std::nullopt, "host"), ElementsAre("d"));
        EXPECT_EQ(box.signals.CountForParticipant(transaction, box.ana), 1);
        box.signals.DeleteForParticipant(transaction, box.ana);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 1);
        box.signals.DeleteForSession(transaction, box.session + 1000);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 1);
        box.signals.DeleteForSession(transaction, box.session);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 0);
        // And with the guest.
        box.Add(transaction, box.ana, "guest", "host", "a");
        LiveParticipants(testDb.GetDatabaseHelper()).DeleteParticipant(transaction, box.ana);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 0);
    });
}

TEST(LiveSignalsTableTest, AnOldMessageIsNotReadAndIsCleanedUp) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalsAge", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        {
            ScopedTestClock clock(transaction, kStart);
            box.Add(transaction, box.ana, "guest", "host", "old");
        }
        ScopedTestClock clock(transaction, kStart + kTenMinutes + 1000000);
        box.Add(transaction, box.ana, "guest", "host", "new");
        EXPECT_THAT(box.Bodies(transaction, std::nullopt, "host"), ElementsAre("new"));
        EXPECT_EQ(CountRows(transaction, "live_signals"), 2);
        EXPECT_EQ(box.signals.DeleteOlderThan(transaction, kTenMinutes), 1);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 1);
        EXPECT_EQ(box.signals.DeleteOlderThan(transaction, kTenMinutes), 0);
    });
}

TEST(LiveSignalsTableTest, KeysAreFoundByHashAndRevoked) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalsKeys", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        LiveGuestViewKeys keys(testDb.GetDatabaseHelper());
        const int64_t host = AddPerson(transaction, testDb, "host@example.com");
        keys.AddKey(transaction, box.ana, "hash-a", host);
        keys.AddKey(transaction, box.bo, "hash-b", host);
        EXPECT_TRUE(keys.FindByHash(transaction, "hash-c").empty());
        const KeyValueTable found = keys.FindByHash(transaction, "hash-a");
        EXPECT_EQ(found.at("participant_id"), std::to_string(box.ana));
        EXPECT_EQ(found.at("revoked_at"), "");
        EXPECT_EQ(found.count("key_hash"), 0u);
        keys.RevokeForParticipant(transaction, box.ana);
        EXPECT_NE(keys.FindByHash(transaction, "hash-a").at("revoked_at"), "");
        EXPECT_EQ(keys.FindByHash(transaction, "hash-b").at("revoked_at"), "");
        keys.RevokeForSession(transaction, box.session);
        EXPECT_NE(keys.FindByHash(transaction, "hash-b").at("revoked_at"), "");
    });
}

}  // namespace
}  // namespace TableHelpers
