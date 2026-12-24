#include "db_schema/make_live_tables.h"

#include <set>
#include <string>

#include <gtest/gtest.h>

#include "business_logic/create_live_tables.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_video_tables.h"
#include "sql_util/database_access/schema_check.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"

namespace DbSchema {
namespace {

using namespace LiveTest;

DatabaseInfo WithoutLive() {
    DatabaseInfo info("live_schema_test");
    MakeFrameworkTables(info);
    MakeVideoTables(info);
    return info;
}

DatabaseInfo ComposedInfo() {
    DatabaseInfo info = WithoutLive();
    MakeLiveTables(info);
    return info;
}

TEST(LiveSchemaTest, CreateLiveTablesBuildsEveryTableAndColumn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSchemaCreate", [&](Transaction& transaction) {
        CreateLiveTables(transaction, ComposedInfo());
        const DbMeta::MissingSchema missing =
            DbMeta::FindMissingSchema(transaction, ComposedInfo());
        EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
    });
}

// The second half: an app that calls none of the live functions gets no live table.
TEST(LiveSchemaTest, TheLiveTablesAreTheseAndOnlyMakeLiveTablesAddsThem) {
    std::set<std::string> added;
    for (const std::string& table : ComposedInfo().GetAllTables()) {
        added.insert(table);
    }
    for (const std::string& table : WithoutLive().GetAllTables()) {
        EXPECT_NE(table.rfind("live_", 0), 0u) << table;
        added.erase(table);
    }
    std::set<std::string> created;
    for (std::string_view table : LiveTableCreationOrder()) {
        created.insert(std::string(table));
    }
    EXPECT_EQ(added, created);
    EXPECT_EQ(added, (std::set<std::string>{ "live_sessions", "live_session_permissions",
        "live_participants", "live_signals", "live_guest_view_keys" }));
}

TEST(LiveSchemaTest, NobodyIsInvitedOrOnStageWithoutConsent) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSchemaConsent", [&](Transaction& transaction) {
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t person = AddPerson(transaction, testDb, "schema-consent@example.com");
        const std::string id = std::to_string(AddParticipant(transaction, testDb, session, person, "requested"));
        for (const char* without : { "agreed_to_recording = false", "agreed_to_being_shown = false",
                 "consented_at = NULL", "consent_version = ''" }) {
            for (const char* status : { "invited", "on_stage" }) {
                EXPECT_TRUE(IsRefused(transaction, std::string("UPDATE live_participants SET status = '")
                    + status + "', " + without + " WHERE id = " + id)) << status << ", " << without;
            }
        }
        EXPECT_FALSE(IsRefused(transaction,
            "UPDATE live_participants SET status = 'on_stage' WHERE id = " + id));
    });
}

TEST(LiveSchemaTest, OneOpenRequestPerPersonAndAnyNumberThatAreOver) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSchemaOpen", [&](Transaction& transaction) {
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t person = AddPerson(transaction, testDb, "schema-open@example.com");
        AddParticipant(transaction, testDb, session, person, "left");
        AddParticipant(transaction, testDb, session, person, "declined");
        AddParticipant(transaction, testDb, session, person, "invited");
        const std::string insert = "INSERT INTO live_participants (live_session_id, person_id, status, is_open) "
            "VALUES (" + std::to_string(session) + ", " + std::to_string(person) + ", ";
        EXPECT_TRUE(IsRefused(transaction, insert + "'requested', true)"));
        // is_open can't be left off to get round it, nor be left on afterwards.
        EXPECT_TRUE(IsRefused(transaction, insert + "'requested', NULL)"));
        EXPECT_TRUE(IsRefused(transaction, insert + "'requested', false)"));
        EXPECT_TRUE(IsRefused(transaction, insert + "'left', true)"));
        EXPECT_FALSE(IsRefused(transaction, insert + "'left', NULL)"));
    });
}

TEST(LiveSchemaTest, UnknownWordsAreRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSchemaWords", [&](Transaction& transaction) {
        AddSession(transaction, testDb, "One");
        EXPECT_TRUE(IsRefused(transaction, "UPDATE live_sessions SET status = 'paused'"));
        EXPECT_TRUE(IsRefused(transaction, "UPDATE live_sessions SET visibility = 'everyone'"));
        EXPECT_TRUE(IsRefused(transaction, "UPDATE live_sessions SET provider = 'vimeo'"));
        EXPECT_FALSE(IsRefused(transaction, "UPDATE live_sessions SET status = 'ended', provider = ''"));
    });
}

// Every foreign key cascades, so the recording isn't one.
TEST(LiveSchemaTest, DeletingTheRecordingKeepsTheSession) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSchemaRecording", [&](Transaction& transaction) {
        AddSession(transaction, testDb, "One", "ended");
        const int64_t owner = AddPerson(transaction, testDb, "schema-recording@example.com");
        TableHelpers::Videos videos(testDb.GetDatabaseHelper());
        const int64_t video = videos.AddVideo(
            transaction, { { "title", "V" }, { "owner_person_id", std::to_string(owner) } });
        transaction.RunSqlStatement("UPDATE live_sessions SET video_id = $1::bigint", std::to_string(video));
        videos.DeleteVideo(transaction, video);
        EXPECT_EQ(CountRows(transaction, "live_sessions"), 1);
    });
}

}  // namespace
}  // namespace DbSchema
