#include "business_logic/live/guest_view_key.h"

#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "business_logic/live/live_session_service.h"
#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Live {
namespace {

using namespace LiveTest;

struct Guests {
    GuestViewKeys keys;
    int64_t session;
    int64_t host;
    int64_t ana;
    int64_t bo;

    Guests(Transaction& transaction, TestDatabaseUtil& testDb)
        : keys(testDb.GetDatabaseHelper()), session(AddSession(transaction, testDb, "One")),
          host(AddPerson(transaction, testDb, "host@example.com")),
          ana(AddParticipant(transaction, testDb, session,
              AddPerson(transaction, testDb, "ana@example.com"), "on_stage")),
          bo(AddParticipant(transaction, testDb, session,
              AddPerson(transaction, testDb, "bo@example.com"), "invited")) {}
};

TEST(GuestViewKeyTest, OpensItsOneGuestAndIsStoredAsAHash) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GuestViewKeyOne", [&](Transaction& transaction) {
        Guests guests(transaction, testDb);
        const std::string anaKey = *guests.keys.Create(transaction, guests.ana, guests.host);
        const std::string boKey = *guests.keys.Create(transaction, guests.bo, guests.host);
        EXPECT_GE(anaKey.size(), 40u);
        EXPECT_NE(anaKey, boKey);
        EXPECT_EQ(guests.keys.Find(transaction, anaKey).participantId, guests.ana);
        EXPECT_EQ(guests.keys.Find(transaction, boKey).participantId, guests.bo);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM live_guest_view_keys k WHERE position($1 in k::text) > 0", anaKey), "0");
        for (const std::string& wrong : { std::string(), anaKey + "x", anaKey.substr(1), std::string(5000, 'a') }) {
            const GuestViewKeys::Lookup lookup = guests.keys.Find(transaction, wrong);
            EXPECT_FALSE(lookup.participantId.has_value());
            EXPECT_FALSE(lookup.isKnown);
        }
    });
}

TEST(GuestViewKeyTest, ANewKeyStopsTheOldOne) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GuestViewKeyNew", [&](Transaction& transaction) {
        Guests guests(transaction, testDb);
        const std::string boKey = *guests.keys.Create(transaction, guests.bo, guests.host);
        const std::string oldKey = *guests.keys.Create(transaction, guests.ana, guests.host);
        const std::string newKey = *guests.keys.Create(transaction, guests.ana, guests.host);
        EXPECT_FALSE(guests.keys.Find(transaction, oldKey).participantId.has_value());
        EXPECT_TRUE(guests.keys.Find(transaction, oldKey).isKnown);
        EXPECT_EQ(guests.keys.Find(transaction, newKey).participantId, guests.ana);
        EXPECT_EQ(guests.keys.Find(transaction, boKey).participantId, guests.bo);
    });
}

TEST(GuestViewKeyTest, StopsWhenTheGuestGoes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GuestViewKeyGone", [&](Transaction& transaction) {
        Guests guests(transaction, testDb);
        const std::string key = *guests.keys.Create(transaction, guests.ana, guests.host);
        // Even when nothing revoked it: the guest's status alone is enough.
        for (const char* status : { "left", "removed", "declined" }) {
            transaction.RunSqlStatement("UPDATE live_participants SET status = $1, is_open = NULL "
                "WHERE id = $2::bigint", status, std::to_string(guests.ana));
            EXPECT_FALSE(guests.keys.Find(transaction, key).participantId.has_value()) << status;
            EXPECT_FALSE(guests.keys.Create(transaction, guests.ana, guests.host).has_value()) << status;
        }
        EXPECT_FALSE(guests.keys.Create(transaction, guests.bo + 1000, guests.host).has_value());
    });
}

TEST(GuestViewKeyTest, StopsWhenTheSessionEnds) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GuestViewKeyEnded", [&](Transaction& transaction) {
        Guests guests(transaction, testDb);
        const std::string anaKey = *guests.keys.Create(transaction, guests.ana, guests.host);
        // Again by the status alone, and then as it really ends.
        transaction.RunSqlStatement("UPDATE live_sessions SET status = 'ended'");
        EXPECT_FALSE(guests.keys.Find(transaction, anaKey).participantId.has_value());
        EXPECT_FALSE(guests.keys.Create(transaction, guests.bo, guests.host).has_value());
        transaction.RunSqlStatement("UPDATE live_sessions SET status = 'live'");
        EXPECT_EQ(guests.keys.Find(transaction, anaKey).participantId, guests.ana);
        LiveSessionService(testDb.GetDatabaseHelper()).End(transaction, guests.session);
        const GuestViewKeys::Lookup ended = guests.keys.Find(transaction, anaKey);
        EXPECT_FALSE(ended.participantId.has_value());
        EXPECT_TRUE(ended.isKnown);
    });
}

TEST(GuestViewKeyTest, ThirtyUnknownKeysFromOneAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GuestViewKeyLimit", [&](Transaction& transaction) {
        const GuestViewKeys keys(testDb.GetDatabaseHelper());
        for (int i = 0; i < GuestViewKeys::kMaxUnknownPerIp; ++i) {
            EXPECT_TRUE(keys.AllowsUnknownFrom(transaction, "203.0.113.9"));
            keys.RecordUnknown(transaction, "203.0.113.9");
        }
        EXPECT_FALSE(keys.AllowsUnknownFrom(transaction, "203.0.113.9"));
        EXPECT_TRUE(keys.AllowsUnknownFrom(transaction, "203.0.113.10"));
        EXPECT_TRUE(keys.AllowsUnknownFrom(transaction, ""));
    });
}

}  // namespace
}  // namespace Live
