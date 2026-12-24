#include "sql_util/table_helpers/live_participants.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/person_merge/person_merge_helper.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace TableHelpers {
namespace {

using namespace LiveTest;

TEST(LiveParticipantsTableTest, AddGetSetStatusDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipantsCrud", [&](Transaction& transaction) {
        LiveParticipants participants(testDb.GetDatabaseHelper());
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t person = AddPerson(transaction, testDb, "ana@example.com");
        const int64_t id = AddParticipant(transaction, testDb, session, person, "requested");
        KeyValueTable row = participants.GetParticipant(transaction, id);
        EXPECT_EQ(row.at("first_name"), "ana");
        EXPECT_EQ(row.at("last_name"), "Guest");
        EXPECT_EQ(row.at("invited_at"), "");

        EXPECT_TRUE(participants.SetStatus(transaction, id, "invited"));
        EXPECT_NE(participants.GetParticipant(transaction, id).at("invited_at"), "");
        EXPECT_TRUE(participants.SetStatus(transaction, id, "on_stage"));
        row = participants.GetParticipant(transaction, id);
        EXPECT_NE(row.at("on_stage_at"), "");
        EXPECT_EQ(row.at("closed_at"), "");
        EXPECT_TRUE(participants.SetStatus(transaction, id, "removed"));
        row = participants.GetParticipant(transaction, id);
        EXPECT_EQ(row.at("status"), "removed");
        EXPECT_NE(row.at("closed_at"), "");

        EXPECT_FALSE(participants.SetStatus(transaction, id + 1000, "left"));
        EXPECT_TRUE(participants.DeleteParticipant(transaction, id));
        EXPECT_FALSE(participants.DeleteParticipant(transaction, id));
        EXPECT_TRUE(participants.GetParticipant(transaction, id).empty());
    });
}

TEST(LiveParticipantsTableTest, FindsListsCountsAndCloses) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipantsFind", [&](Transaction& transaction) {
        LiveParticipants participants(testDb.GetDatabaseHelper());
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t other = AddSession(transaction, testDb, "Two", "ended");
        const int64_t ana = AddPerson(transaction, testDb, "ana@example.com");
        const int64_t bo = AddPerson(transaction, testDb, "bo@example.com");
        EXPECT_TRUE(participants.FindLatest(transaction, session, ana).empty());
        // An open row wins over a newer one that's over, as a merge can leave.
        const int64_t open = AddParticipant(transaction, testDb, session, ana, "invited");
        AddParticipant(transaction, testDb, session, ana, "left");
        const int64_t boId = AddParticipant(transaction, testDb, session, bo, "requested");
        const int64_t elsewhere = AddParticipant(transaction, testDb, other, bo, "on_stage");
        EXPECT_EQ(participants.FindLatest(transaction, session, ana).at("id"), std::to_string(open));
        EXPECT_EQ(participants.ListForSession(transaction, session).size(), 3u);
        EXPECT_EQ(participants.CountWithTheHost(transaction, session), 1);
        EXPECT_EQ(participants.FindWithAHost(transaction, ana).at("id"), std::to_string(open));
        // On stage, but in a session that is over.
        EXPECT_TRUE(participants.FindWithAHost(transaction, bo).empty());

        participants.CloseAll(transaction, session);
        EXPECT_EQ(StatusOf(transaction, open), "left");
        EXPECT_EQ(StatusOf(transaction, boId), "left");
        EXPECT_EQ(StatusOf(transaction, elsewhere), "on_stage");
        EXPECT_EQ(participants.CountWithTheHost(transaction, session), 0);
        LiveSessions(testDb.GetDatabaseHelper()).DeleteSession(transaction, session);
        EXPECT_EQ(CountRows(transaction, "live_participants"), 1);
    });
}

TEST(LiveParticipantsTableTest, SignalsAreCountedByTheMinute) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipantsCount", [&](Transaction& transaction) {
        LiveParticipants participants(testDb.GetDatabaseHelper());
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t id = AddParticipant(transaction, testDb, session,
            AddPerson(transaction, testDb, "ana@example.com"), "on_stage");
        {
            ScopedTestClock clock(transaction, kStart);
            EXPECT_EQ(participants.CountSignal(transaction, id), 1);
            EXPECT_EQ(participants.CountSignal(transaction, id), 2);
        }
        ScopedTestClock later(transaction, kStart + 61LL * 1000000);
        EXPECT_EQ(participants.CountSignal(transaction, id), 1);
    });
}

// An app needs no rule of its own for this table to merge two accounts, even when both
// have asked to join the same session.
TEST(LiveParticipantsTableTest, MergingTwoAccountsKeepsOneOpenRequest) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipantsMerge", [&](Transaction& transaction) {
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t kept = AddPerson(transaction, testDb, "kept@example.com");
        const int64_t duplicate = AddPerson(transaction, testDb, "duplicate@example.com");
        const int64_t keptRow = AddParticipant(transaction, testDb, session, kept, "requested");
        AddParticipant(transaction, testDb, session, duplicate, "requested");
        AddParticipant(transaction, testDb, session, duplicate, "left");
        PersonMerge::PersonMergeHelper merger(
            testDb.GetDatabaseHelper(), PersonMerge::PersonMergeRules::Framework());
        const auto result = merger.Merge(transaction, kept, duplicate, std::nullopt);
        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(CountRows(transaction, "live_participants WHERE person_id = " + std::to_string(kept)), 2);
        EXPECT_EQ(LiveParticipants(testDb.GetDatabaseHelper())
            .FindLatest(transaction, session, kept).at("id"), std::to_string(keptRow));
    });
}

}  // namespace
}  // namespace TableHelpers
