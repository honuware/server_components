#include "business_logic/live/live_records.h"

#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Live {
namespace {

TEST(LiveRecordsTest, ReadsARowWithAndWithoutItsNulls) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveRecords", [&](Transaction& transaction) {
        TableHelpers::LiveSessions sessions(testDb.GetDatabaseHelper());
        const int64_t id = LiveTest::AddSession(transaction, testDb, "One", "scheduled", "signed_in");
        LiveSessionRecord session = LiveSessionFromKeyValueTable(sessions.GetSession(transaction, id));
        EXPECT_EQ(session.id, id);
        EXPECT_EQ(session.title, "One");
        EXPECT_EQ(session.scheduledStartAtUs, LiveTest::kStart);
        EXPECT_EQ(session.broadcastId, "00123456789");
        EXPECT_EQ(session.visibility, "signed_in");
        EXPECT_FALSE(session.videoId.has_value());
        EXPECT_FALSE(session.startedAtUs.has_value());
        EXPECT_GT(session.createdAtUs, 0);
        sessions.UpdateSession(transaction, id,
            { { "video_id", "7" }, { "started_at", "8" }, { "ended_at", "9" } });
        session = LiveSessionFromKeyValueTable(sessions.GetSession(transaction, id));
        EXPECT_EQ(session.videoId, 7);
        EXPECT_EQ(session.startedAtUs, 8);
        EXPECT_EQ(session.endedAtUs, 9);

        const int64_t person = LiveTest::AddPerson(transaction, testDb, "ana@example.com");
        const ParticipantRecord guest = ParticipantFromKeyValueTable(
            TableHelpers::LiveParticipants(testDb.GetDatabaseHelper()).GetParticipant(transaction,
                LiveTest::AddParticipant(transaction, testDb, id, person, "requested")));
        EXPECT_EQ(guest.sessionId, id);
        EXPECT_EQ(guest.personId, person);
        EXPECT_EQ(guest.name, "ana Guest");
        EXPECT_TRUE(guest.confirmedAdult);
        EXPECT_EQ(guest.consentedAtUs, LiveTest::kStart);
        EXPECT_EQ(guest.consentVersion, "test");
        EXPECT_FALSE(guest.invitedAtUs.has_value());
    });
}

TEST(LiveRecordsTest, OpenWithTheHostAndConsented) {
    LiveSessionRecord session;
    for (const std::string& status : { "scheduled", "live", "ended", "cancelled" }) {
        session.status = status;
        EXPECT_EQ(session.IsOpen(), status == "scheduled" || status == "live") << status;
    }
    ParticipantRecord guest;
    for (const std::string& status :
         { "requested", "invited", "on_stage", "declined", "left", "removed" }) {
        guest.status = status;
        EXPECT_EQ(guest.IsWithTheHost(), status == "invited" || status == "on_stage") << status;
    }
    guest.agreedToRecording = true;
    guest.agreedToBeingShown = true;
    guest.consentedAtUs = 5;
    guest.consentVersion = "v";
    EXPECT_TRUE(guest.HasConsented());
    ParticipantRecord without = guest;
    without.agreedToRecording = false;
    EXPECT_FALSE(without.HasConsented());
    without = guest;
    without.agreedToBeingShown = false;
    EXPECT_FALSE(without.HasConsented());
    without = guest;
    without.consentedAtUs.reset();
    EXPECT_FALSE(without.HasConsented());
}

}  // namespace
}  // namespace Live
