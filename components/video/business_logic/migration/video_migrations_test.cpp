#include "business_logic/migration/video_migrations.h"

#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/create_video_tables.h"
#include "business_logic/migration/framework_migrations.h"
#include "business_logic/migration/migration_namespace.h"
#include "business_logic/migration/migration_runner.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_video_tables.h"
#include "db_schema/videos.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/database_access/schema_check.h"
#include "test/src/util/database_test_helper.h"

namespace Migration {
namespace {

DbSchema::DatabaseInfo ComposedInfo() {
    DbSchema::DatabaseInfo info("video_migrations_test");
    DbSchema::MakeFrameworkTables(info);
    DbSchema::MakeVideoTables(info);
    return info;
}

void DropVideoTables(Transaction& transaction) {
    for (std::string_view table : VideoTableCreationOrder()) {
        DbOps::DropTable(transaction, table);
    }
}

bool HasPrimaryIndex(Transaction& transaction) {
    for (const auto& index : DbMeta::ListUniqueIndexes(transaction, "video_sources")) {
        if (index.predicate == "is_primary") {
            return true;
        }
    }
    return false;
}

std::string ManageVideosCount(Transaction& transaction) {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM permissions WHERE name = $1",
        std::string(DbSchema::kPermissionManageVideos));
}

TEST(VideoMigrationsTest, IdsAreInTheComponentsOwnNamespace) {
    const std::vector<Migration> migrations = BuildVideoMigrations();
    ASSERT_FALSE(migrations.empty());
    EXPECT_EQ(migrations[0].id, "honuware_video/0001_video_tables");
    std::set<std::string> ids;
    for (const Migration& migration : migrations) {
        EXPECT_EQ(migration.id.rfind(std::string(kVideoMigrationNamespace) + "/", 0), 0u) << migration.id;
        EXPECT_TRUE(ids.insert(migration.id).second) << migration.id << " appears twice";
        EXPECT_TRUE(static_cast<bool>(migration.apply)) << migration.id;
    }
    // Opt-in: the stream every app runs has none of it.
    for (const Migration& migration : BuildFrameworkMigrations()) {
        EXPECT_EQ(migration.id.find("video"), std::string::npos) << migration.id;
    }
}

TEST(VideoMigrationsTest, TwiceOnADatabaseWithoutTheTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMigrationsMissing", [&](Transaction& transaction) {
        DropVideoTables(transaction);
        ASSERT_FALSE(DbMeta::FindMissingSchema(transaction, ComposedInfo()).Empty());
        const std::vector<Migration> migrations = BuildVideoMigrations();

        for (const Migration& migration : migrations) {
            migration.apply(transaction);
        }
        const DbMeta::MissingSchema missing =
            DbMeta::FindMissingSchema(transaction, ComposedInfo());
        EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
        EXPECT_TRUE(HasPrimaryIndex(transaction));
        EXPECT_EQ(ManageVideosCount(transaction), "1");

        const int64_t owner = testDb.AddPerson(transaction, "migrate@example.com", "M", "G", "hash");
        transaction.RunSqlStatement(
            "INSERT INTO videos (title, owner_person_id) VALUES ('Kept', $1::bigint)",
            std::to_string(owner));
        for (const Migration& migration : migrations) {
            EXPECT_NO_THROW(migration.apply(transaction)) << migration.id;
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM videos WHERE title = 'Kept'"), "1");
        EXPECT_EQ(ManageVideosCount(transaction), "1");
    });
}

TEST(VideoMigrationsTest, TwiceOnADatabaseThatHasTheTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMigrationsPresent", [&](Transaction& transaction) {
        // A new database: the app's create_database made everything, and
        // schema_migrations is empty.
        CreateVideoTables(transaction, ComposedInfo());
        PopulateVideoSeedData(transaction);
        PopulateVideoAdminMetadata(transaction);
        const int64_t owner = testDb.AddPerson(transaction, "fresh@example.com", "F", "R", "hash");
        transaction.RunSqlStatement(
            "INSERT INTO videos (title, owner_person_id) VALUES ('Seeded', $1::bigint)",
            std::to_string(owner));

        const std::vector<Migration> migrations = BuildVideoMigrations();
        for (int run = 0; run < 2; ++run) {
            for (const Migration& migration : migrations) {
                EXPECT_NO_THROW(migration.apply(transaction)) << migration.id << " run " << run;
            }
        }

        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "1");
        EXPECT_EQ(ManageVideosCount(transaction), "1");
        EXPECT_TRUE(HasPrimaryIndex(transaction));
    });
}

// A database that had 0001 before templates and chapters existed.
TEST(VideoMigrationsTest, TemplatesAndChaptersReachADatabaseThatHasOnlyTheFirst) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMigrationsLater", [&](Transaction& transaction) {
        DropVideoTables(transaction);
        const std::vector<Migration> migrations = BuildVideoMigrations();
        ASSERT_EQ(migrations.size(), 3u);
        EXPECT_EQ(migrations[1].id, "honuware_video/0002_video_templates");
        EXPECT_EQ(migrations[2].id, "honuware_video/0003_video_chapters");
        migrations[0].apply(transaction);
        for (const char* table : { "video_chapters", "chapter_kinds", "video_templates" }) {
            DbOps::DropTable(transaction, table);
        }

        migrations[1].apply(transaction);
        migrations[2].apply(transaction);
        const DbMeta::MissingSchema missing =
            DbMeta::FindMissingSchema(transaction, ComposedInfo());
        EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
        bool hasDefaultIndex = false;
        for (const auto& index : DbMeta::ListUniqueIndexes(transaction, "video_templates")) {
            hasDefaultIndex = hasDefaultIndex || index.predicate == "is_default";
        }
        EXPECT_TRUE(hasDefaultIndex);

        // A site renames a kind and saves a template; a second run keeps both.
        transaction.RunSqlStatement("UPDATE chapter_kinds SET name = 'Theory' WHERE name = 'Explanation'");
        transaction.RunSqlStatement(
            "INSERT INTO video_templates (name, kind, design) VALUES ('Kept', 'intro', '{}')");
        const std::string contents =
            "SELECT string_agg(name, ',' ORDER BY id) || (SELECT string_agg(name, ',') "
            "FROM video_templates) FROM chapter_kinds";
        const std::string before = transaction.RunSqlStatementReturningOneValue(contents);
        EXPECT_EQ(before, "Theory,Breakdown,Demo,Practice,Q&AKept");
        migrations[1].apply(transaction);
        migrations[2].apply(transaction);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(contents), before);
    });
}

// Through the runner an app's --migrate uses: recorded once, skipped after.
TEST(VideoMigrationsTest, TheRunnerAppliesItOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMigrationsRunner", [&](Transaction& transaction) {
        DropVideoTables(transaction);
        MigrationRunner runner(testDb.GetDatabaseHelper());
        const std::vector<Migration> migrations = BuildVideoMigrations();

        EXPECT_TRUE(runner.ApplyOne(transaction, migrations[0]));
        EXPECT_TRUE(runner.IsApplied(transaction, "honuware_video/0001_video_tables"));
        EXPECT_FALSE(runner.ApplyOne(transaction, migrations[0]));
    });
}

}  // namespace
}  // namespace Migration
