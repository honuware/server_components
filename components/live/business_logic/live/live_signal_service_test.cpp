#include "business_logic/live/live_signal_service.h"

#include <optional>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace Live {
namespace {

using namespace LiveTest;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using Outcome = SendSignalResult::Outcome;

struct Mailbox {
    LiveSignalService service;
    int64_t session;
    int64_t anaPerson;
    int64_t ana;
    int64_t bo;

    Mailbox(Transaction& transaction, TestDatabaseUtil& testDb)
        : service(testDb.GetDatabaseHelper()), session(AddSession(transaction, testDb, "One")),
          anaPerson(AddPerson(transaction, testDb, "ana@example.com")),
          ana(AddParticipant(transaction, testDb, session, anaPerson, "on_stage")),
          bo(AddParticipant(transaction, testDb, session,
              AddPerson(transaction, testDb, "bo@example.com"), "invited")) {}

    Outcome Send(Transaction& transaction, int64_t guest, const std::string& from,
        const std::string& to, const std::string& body, const std::string& kind = "candidate") {
        return service.Send(transaction, guest, from, to, kind, body).outcome;
    }
};

std::vector<std::string> Bodies(const std::optional<std::vector<SignalRecord>>& signals) {
    if (!signals.has_value()) {
        return { "(no such guest)" };
    }
    std::vector<std::string> bodies;
    for (const SignalRecord& signal : *signals) {
        bodies.push_back(signal.body);
    }
    return bodies;
}

TEST(LiveSignalServiceTest, EachReaderGetsOnlyTheirOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceReaders", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        const int64_t first = box.service.Send(transaction, box.ana, "guest", "host", "offer", "ana offers").id;
        box.Send(transaction, box.bo, "guest", "host", "bo to host");
        box.Send(transaction, box.ana, "host", "guest", "host to ana");
        box.Send(transaction, box.bo, "host", "guest", "host to bo");
        box.Send(transaction, box.ana, "guest", "view", "ana to view");
        box.Send(transaction, box.ana, "view", "guest", "view to ana");
        EXPECT_THAT(Bodies(box.service.ReadForHost(transaction, box.session, 0)),
            ElementsAre("ana offers", "bo to host"));
        EXPECT_THAT(Bodies(box.service.ReadForHost(transaction, box.session, first)), ElementsAre("bo to host"));
        EXPECT_THAT(Bodies(box.service.ReadForGuest(transaction, box.ana, 0)),
            ElementsAre("host to ana", "view to ana"));
        EXPECT_THAT(Bodies(box.service.ReadForGuest(transaction, box.bo, 0)), ElementsAre("host to bo"));
        EXPECT_THAT(Bodies(box.service.ReadForView(transaction, box.ana, 0)), ElementsAre("ana to view"));
        EXPECT_THAT(Bodies(box.service.ReadForView(transaction, box.bo, 0)), IsEmpty());
        const SignalRecord signal = box.service.ReadForHost(transaction, box.session, 0)->front();
        EXPECT_EQ(signal.id, first);
        EXPECT_EQ(signal.participantId, box.ana);
        EXPECT_EQ(signal.sender, "guest");
        EXPECT_EQ(signal.kind, "offer");
        EXPECT_GT(signal.createdAtUs, 0);
    });
}

TEST(LiveSignalServiceTest, RefusedAtOnceWhenNotWithTheHost) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceGone", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        const auto expectClosed = [&](const std::string& why) {
            EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "x"), Outcome::NotFound) << why;
            EXPECT_EQ(box.Send(transaction, box.ana, "host", "guest", "x"), Outcome::NotFound) << why;
            EXPECT_EQ(box.Send(transaction, box.ana, "view", "guest", "x"), Outcome::NotFound) << why;
            EXPECT_FALSE(box.service.ReadForGuest(transaction, box.ana, 0).has_value()) << why;
            EXPECT_FALSE(box.service.ReadForView(transaction, box.ana, 0).has_value()) << why;
            EXPECT_FALSE(box.service.FindGuest(transaction, box.session, box.anaPerson).has_value()) << why;
        };
        ASSERT_EQ(box.service.FindGuest(transaction, box.session, box.anaPerson)->id, box.ana);
        EXPECT_FALSE(box.service.FindGuest(transaction, box.session + 1000, box.anaPerson).has_value());
        for (const std::string& status : { "requested", "declined", "left", "removed" }) {
            transaction.RunSqlStatement(
                "UPDATE live_participants SET status = $1::text, is_open = "
                "CASE WHEN $1::text = 'requested' THEN true END WHERE id = $2::bigint",
                status, std::to_string(box.ana));
            expectClosed(status);
            // The others go on.
            EXPECT_EQ(box.Send(transaction, box.bo, "guest", "host", "x"), Outcome::Sent);
        }
        transaction.RunSqlStatement(
            "UPDATE live_participants SET status = 'on_stage', is_open = true WHERE id = $1::bigint",
            std::to_string(box.ana));
        EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "x"), Outcome::Sent);
        transaction.RunSqlStatement("UPDATE live_sessions SET status = 'ended'");
        expectClosed("ended");
        EXPECT_FALSE(box.service.ReadForHost(transaction, box.session, 0).has_value());
        EXPECT_FALSE(box.service.ReadForHost(transaction, box.session + 1000, 0).has_value());
    });
}

TEST(LiveSignalServiceTest, RefusesWhatIsWrongNamingTheField) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceInvalid", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        const auto field = [&](const std::string& from, const std::string& to,
                               const std::string& kind, const std::string& body) {
            const SendSignalResult result = box.service.Send(transaction, box.ana, from, to, kind, body);
            EXPECT_EQ(result.outcome, Outcome::Invalid);
            return result.field;
        };
        EXPECT_EQ(field("guest", "guest", "offer", "x"), "to");
        EXPECT_EQ(field("guest", "", "offer", "x"), "to");
        EXPECT_EQ(field("view", "host", "offer", "x"), "to");
        EXPECT_EQ(field("host", "view", "offer", "x"), "to");
        EXPECT_EQ(field("guest", "host", "hello", "x"), "kind");
        EXPECT_EQ(field("guest", "host", "offer", std::string(32 * 1024 + 1, 'x')), "body");
        EXPECT_EQ(field("guest", "host", "offer", std::string("a\0b", 3)), "body");
        EXPECT_EQ(field("guest", "host", "offer", "\xff"), "body");
        EXPECT_EQ(CountRows(transaction, "live_signals"), 0);
        // As long as it may be, and with the line ends a description has.
        EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", std::string(32 * 1024, 'x')), Outcome::Sent);
        EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "v=0\r\ns=-\r\n"), Outcome::Sent);
        EXPECT_THAT(Bodies(box.service.ReadForHost(transaction, box.session, 0)),
            ElementsAre(::testing::SizeIs(32 * 1024), "v=0\r\ns=-\r\n"));
    });
}

TEST(LiveSignalServiceTest, ByeDeletesWhatTheTwoSaid) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceBye", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        box.Send(transaction, box.ana, "guest", "host", "a");
        box.Send(transaction, box.ana, "host", "guest", "b");
        box.Send(transaction, box.ana, "guest", "view", "c");
        box.Send(transaction, box.bo, "guest", "host", "d");
        EXPECT_EQ(box.Send(transaction, box.ana, "host", "guest", "", "bye"), Outcome::Sent);
        EXPECT_THAT(Bodies(box.service.ReadForHost(transaction, box.session, 0)), ElementsAre("d"));
        EXPECT_THAT(Bodies(box.service.ReadForGuest(transaction, box.ana, 0)), ElementsAre(""));
        EXPECT_THAT(Bodies(box.service.ReadForView(transaction, box.ana, 0)), ElementsAre("c"));
    });
}

TEST(LiveSignalServiceTest, OldMessagesGoAtTheNextRead) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceOld", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        {
            ScopedTestClock clock(transaction, kStart);
            box.Send(transaction, box.ana, "guest", "host", "old");
        }
        ScopedTestClock later(transaction, kStart + LiveSignalService::kMaxAgeUs + 1000000);
        EXPECT_THAT(Bodies(box.service.ReadForHost(transaction, box.session, 0)), IsEmpty());
        EXPECT_EQ(CountRows(transaction, "live_signals"), 0);
    });
}

TEST(LiveSignalServiceTest, TheJobDeletesOldMessagesWithNoRead) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceJob", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        {
            ScopedTestClock clock(transaction, kStart);
            box.Send(transaction, box.ana, "guest", "host", "old");
        }
        {
            ScopedTestClock clock(transaction, kStart + LiveSignalService::kCleanupAgeUs - 60LL * 1000000);
            EXPECT_EQ(box.service.DeleteOld(transaction), 0);
        }
        // Two runs a minute apart still come before the ten minutes are up.
        static_assert(LiveSignalService::kCleanupAgeUs + 120LL * 1000000 <= LiveSignalService::kMaxAgeUs);
        ScopedTestClock clock(transaction, kStart + LiveSignalService::kCleanupAgeUs + 1000000);
        EXPECT_EQ(box.service.DeleteOld(transaction), 1);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 0);
    });
}

TEST(LiveSignalServiceTest, ThreeHundredAMinuteAndThreeHundredWaiting) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignalServiceLimits", [&](Transaction& transaction) {
        Mailbox box(transaction, testDb);
        {
            ScopedTestClock clock(transaction, kStart);
            for (int i = 0; i < LiveSignalService::kMaxPerMinute; ++i) {
                ASSERT_EQ(box.Send(transaction, box.ana, "guest", "host", std::to_string(i)), Outcome::Sent);
            }
            EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "x"), Outcome::TooMany);
            EXPECT_EQ(box.Send(transaction, box.bo, "guest", "host", "x"), Outcome::Sent);
        }
        ScopedTestClock later(transaction, kStart + 120LL * 1000000);
        // A new minute, and nobody has cleared what's waiting. A bye does.
        EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "x"), Outcome::TooMany);
        EXPECT_EQ(box.service.ReadForHost(transaction, box.session, 0)->size(), 100u);
        EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "", "bye"), Outcome::Sent);
        EXPECT_EQ(box.Send(transaction, box.ana, "guest", "host", "x"), Outcome::Sent);
    });
}

}  // namespace
}  // namespace Live
