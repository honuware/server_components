#include "business_logic/migration/live_migrations.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/create_live_tables.h"
#include "business_logic/migration/framework_migrations.h"
#include "business_logic/migration/migration_runner.h"
#include "business_logic/migration/video_migrations.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_live_tables.h"
#include "db_schema/make_video_tables.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/database_access/schema_check.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Migration {
namespace {

using LiveTest::CountRows;

DbSchema::DatabaseInfo ComposedInfo() {
    DbSchema::DatabaseInfo info("live_migrations_test");
    DbSchema::MakeFrameworkTables(info);
    DbSchema::MakeVideoTables(info);
    DbSchema::MakeLiveTables(info);
    return info;
}

void DropLiveTables(Transaction& transaction) {
    const std::vector<std::string_view>& tables = LiveTableCreationOrder();
    for (auto table = tables.rbegin(); table != tables.rend(); ++table) {
        DbOps::DropTable(transaction, *table);
    }
}

void AddRows(Transaction& transaction, TestDatabaseUtil& testDb) {
    const int64_t session = LiveTest::AddSession(transaction, testDb, "Kept");
    const int64_t person = LiveTest::AddPerson(transaction, testDb, "migrate-live@example.com");
    LiveTest::AddParticipant(transaction, testDb, session, person, "on_stage");
}

void ExpectWholeAndKept(Transaction& transaction) {
    const DbMeta::MissingSchema missing = DbMeta::FindMissingSchema(transaction, ComposedInfo());
    EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
    EXPECT_EQ(CountRows(transaction, "live_sessions WHERE title = 'Kept' AND status = 'live'"), 1);
    EXPECT_EQ(CountRows(transaction, "live_participants WHERE status = 'on_stage'"), 1);
    EXPECT_EQ(CountRows(transaction, "admin_column_redactions WHERE table_name LIKE 'live%'"), 2);
    EXPECT_EQ(CountRows(transaction, "pg_indexes WHERE indexname IN "
        "('live_signals_session_id_idx', 'live_signals_created_at_idx')"), 2);
}

TEST(LiveMigrationsTest, IdsAreInTheComponentsOwnNamespace) {
    std::vector<std::string> ids;
    for (const Migration& migration : BuildLiveMigrations()) {
        ids.push_back(migration.id);
    }
    EXPECT_EQ(ids, (std::vector<std::string>{ "honuware_live/0001_live_sessions",
        "honuware_live/0002_live_participants", "honuware_live/0003_live_signals" }));
    // Opt-in: neither the stream every app runs nor the video one has any of it.
    for (const std::vector<Migration>& stream : { BuildFrameworkMigrations(), BuildVideoMigrations() }) {
        for (const Migration& migration : stream) {
            EXPECT_EQ(migration.id.find("live"), std::string::npos) << migration.id;
        }
    }
}

TEST(LiveMigrationsTest, TwiceOnADatabaseWithoutTheTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveMigrationsMissing", [&](Transaction& transaction) {
        DropLiveTables(transaction);
        ASSERT_FALSE(DbMeta::FindMissingSchema(transaction, ComposedInfo()).Empty());
        for (const Migration& migration : BuildLiveMigrations()) {
            migration.apply(transaction);
        }
        AddRows(transaction, testDb);
        ExpectWholeAndKept(transaction);
        for (const Migration& migration : BuildLiveMigrations()) {
            EXPECT_NO_THROW(migration.apply(transaction)) << migration.id;
        }
        ExpectWholeAndKept(transaction);
    });
}

TEST(LiveMigrationsTest, TwiceOnADatabaseThatHasTheTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveMigrationsPresent", [&](Transaction& transaction) {
        CreateLiveTables(transaction, ComposedInfo());
        PopulateLiveAdminMetadata(transaction);
        AddRows(transaction, testDb);
        for (int run = 0; run < 2; ++run) {
            for (const Migration& migration : BuildLiveMigrations()) {
                EXPECT_NO_THROW(migration.apply(transaction)) << migration.id << " run " << run;
            }
        }
        ExpectWholeAndKept(transaction);
    });
}

TEST(LiveMigrationsTest, TheRunnerAppliesEachOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveMigrationsRunner", [&](Transaction& transaction) {
        DropLiveTables(transaction);
        MigrationRunner runner(testDb.GetDatabaseHelper());
        for (const Migration& migration : BuildLiveMigrations()) {
            EXPECT_TRUE(runner.ApplyOne(transaction, migration)) << migration.id;
            EXPECT_FALSE(runner.ApplyOne(transaction, migration)) << migration.id;
        }
    });
}

}  // namespace
}  // namespace Migration
