#include "sql_util/table_helpers/live_sessions.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace TableHelpers {
namespace {

using namespace LiveTest;
using ::testing::ElementsAre;

std::vector<std::string> Titles(const KeyValueTableArray& rows) {
    std::vector<std::string> titles;
    for (const KeyValueTable& row : rows) {
        titles.push_back(row.at("title"));
    }
    return titles;
}

TEST(LiveSessionsTableTest, AddGetUpdateDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsCrud", [&](Transaction& transaction) {
        LiveSessions sessions(testDb.GetDatabaseHelper());
        const int64_t id = sessions.AddSession(transaction, { { "title", "now_us()" },
            { "scheduled_start_at", "5" }, { "video_id", "" } });
        KeyValueTable row = sessions.GetSession(transaction, id);
        EXPECT_EQ(row.at("title"), "now_us()");
        EXPECT_EQ(row.at("status"), "scheduled");
        EXPECT_EQ(row.at("visibility"), "private");
        EXPECT_EQ(row.at("broadcast_id"), "");
        EXPECT_EQ(row.at("video_id"), "");

        // An all-digit broadcast ID is text.
        EXPECT_TRUE(sessions.UpdateSession(transaction, id,
            { { "video_id", "7" }, { "provider", "youtube" }, { "broadcast_id", "00123456789" } }));
        row = sessions.LockSession(transaction, id);
        EXPECT_EQ(row.at("broadcast_id"), "00123456789");
        EXPECT_EQ(row.at("video_id"), "7");
        EXPECT_TRUE(sessions.UpdateSession(transaction, id, { { "video_id", "" }, { "broadcast_id", "" } }));
        row = sessions.GetSession(transaction, id);
        EXPECT_EQ(row.at("video_id"), "");
        EXPECT_EQ(row.at("broadcast_id"), "");

        EXPECT_FALSE(sessions.UpdateSession(transaction, id + 1000, { { "title", "No" } }));
        EXPECT_TRUE(sessions.DeleteSession(transaction, id));
        EXPECT_FALSE(sessions.DeleteSession(transaction, id));
        EXPECT_TRUE(sessions.GetSession(transaction, id).empty());
        EXPECT_TRUE(sessions.LockSession(transaction, id).empty());
    });
}

TEST(LiveSessionsTableTest, UpcomingAndLive) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsUpcoming", [&](Transaction& transaction) {
        constexpr int64_t kHour = 3600LL * 1000000;
        ScopedTestClock clock(transaction, kStart);
        LiveSessions sessions(testDb.GetDatabaseHelper());
        const auto add = [&](const std::string& title, const std::string& status, int64_t start) {
            sessions.UpdateSession(transaction, AddSession(transaction, testDb, title, status),
                { { "scheduled_start_at", std::to_string(start) } });
        };
        add("Next week", "scheduled", kStart + 168 * kHour);
        add("Tomorrow", "scheduled", kStart + 24 * kHour);
        add("A bit late", "scheduled", kStart - kHour);
        add("Forgotten", "scheduled", kStart - 25 * kHour);
        add("On now", "live", kStart - 30 * kHour);
        add("Over", "ended", kStart - kHour);
        add("Called off", "cancelled", kStart + kHour);
        EXPECT_THAT(Titles(sessions.ListUpcomingAndLive(transaction)),
            ElementsAre("On now", "A bit late", "Tomorrow", "Next week"));
        EXPECT_THAT(Titles(sessions.ListAll(transaction)), ElementsAre("Next week", "Tomorrow",
            "Called off", ::testing::AnyOf("Over", "A bit late"), ::testing::AnyOf("Over", "A bit late"),
            "Forgotten", "On now"));
    });
}

TEST(LiveSessionsTableTest, PermissionsAreReplacedAndGoWithTheSession) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsPermissions", [&](Transaction& transaction) {
        LiveSessions sessions(testDb.GetDatabaseHelper());
        const int64_t id = AddSession(transaction, testDb, "One");
        const int64_t other = AddSession(transaction, testDb, "Two");
        std::vector<int64_t> permissions;
        for (const char* name : { "live_gold", "live_silver", "live_bronze" }) {
            permissions.push_back(std::stoll(transaction.RunSqlStatementReturningOneValue(
                "INSERT INTO permissions (name, description) VALUES ($1, 'x') RETURNING id", name)));
        }
        sessions.ReplacePermissions(transaction, id, { permissions[0], permissions[1], permissions[1] });
        sessions.ReplacePermissions(transaction, other, { permissions[2] });
        EXPECT_THAT(sessions.PermissionIds(transaction, id), ElementsAre(permissions[0], permissions[1]));
        sessions.ReplacePermissions(transaction, id, { permissions[2] });
        EXPECT_THAT(sessions.PermissionIds(transaction, id), ElementsAre(permissions[2]));
        EXPECT_EQ(sessions.ListPermissions(transaction).size(), 2u);
        sessions.DeleteSession(transaction, id);
        EXPECT_EQ(sessions.ListPermissions(transaction).size(), 1u);
    });
}

}  // namespace
}  // namespace TableHelpers
