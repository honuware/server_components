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
#include "db_schema/video_library.h"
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

// Takes away what 0004 adds, leaving the database as one that ran the first
// three before finding videos existed.
void MakeItADatabaseFromBeforeFindingVideos(Transaction& transaction) {
    for (const char* table : { "video_saved_views", "video_saves", "video_watches",
             "video_tag_assignments", "video_tags", "video_instructors" }) {
        DbOps::DropTable(transaction, table);
    }
    transaction.RunSqlStatement(
        "ALTER TABLE videos DROP COLUMN category_id, DROP COLUMN added_at");
    DbOps::DropTable(transaction, "video_categories");
}

// Every column, index and constraint of the tables finding videos touches, as
// text, so two runs can be compared.
std::string LibrarySchema(Transaction& transaction) {
    const std::string tables =
        "('videos', 'video_categories', 'video_instructors', 'video_tags', "
        "'video_tag_assignments', 'video_watches', 'video_saves', 'video_saved_views')";
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT (SELECT string_agg(table_name || '.' || column_name || ':' || data_type || ':' "
        "|| is_nullable, ',' ORDER BY table_name, column_name) FROM information_schema.columns "
        "WHERE table_schema = current_schema() AND table_name IN " + tables + ") || ' ' || "
        "(SELECT string_agg(indexname, ',' ORDER BY indexname) FROM pg_indexes "
        "WHERE schemaname = current_schema() AND tablename IN " + tables + ") || ' ' || "
        "(SELECT string_agg(conname, ',' ORDER BY conname) FROM pg_constraint c "
        "JOIN pg_class t ON t.oid = c.conrelid WHERE t.relname IN " + tables + ")");
}

TEST(VideoMigrationsTest, FindingVideosReachesADatabaseMadeBeforeIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMigrationsFinding", [&](Transaction& transaction) {
        const std::vector<Migration> migrations = BuildVideoMigrations();
        ASSERT_EQ(migrations.size(), 5u);
        EXPECT_EQ(migrations[3].id, "honuware_video/0004_finding_videos");
        // What a new database has, to compare with.
        DbSchema::CreateVideoLibraryIndexes(transaction);
        const std::string asNew = LibrarySchema(transaction);

        MakeItADatabaseFromBeforeFindingVideos(transaction);
        ASSERT_FALSE(DbMeta::FindMissingSchema(transaction, ComposedInfo()).Empty());
        const std::string owner = std::to_string(
            testDb.AddPerson(transaction, "migration-owner@example.com", "M", "O", "hash"));
        const auto addVideo = [&](const std::string& title, const std::string& status) {
            return transaction.RunSqlStatementReturningOneValue(
                "INSERT INTO videos (title, owner_person_id, status, created_at) "
                "VALUES ($1, $2::bigint, $3, 1700000000000000) RETURNING id",
                title, owner, status);
        };
        const std::string onTheSite = addVideo("On the site", "ready");
        const std::string draft = addVideo("Draft", "draft");
        const auto addedAt = [&](const std::string& id) {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT COALESCE(added_at::text, 'none') FROM videos WHERE id = $1::bigint", id);
        };

        migrations[3].apply(transaction);

        const DbMeta::MissingSchema missing =
            DbMeta::FindMissingSchema(transaction, ComposedInfo());
        EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
        EXPECT_EQ(LibrarySchema(transaction), asNew);
        // An older video that's on the site gets the time it was made; a draft none.
        EXPECT_EQ(addedAt(onTheSite), "1700000000000000");
        EXPECT_EQ(addedAt(draft), "none");

        // Running it twice changes nothing: not the schema, not a row someone has
        // changed since, and not a video made ready by hand in between.
        transaction.RunSqlStatement("INSERT INTO video_categories (name) VALUES ('Rope')");
        transaction.RunSqlStatement(
            "UPDATE videos SET added_at = 42, category_id = (SELECT id FROM video_categories) "
            "WHERE id = $1::bigint", onTheSite);
        transaction.RunSqlStatement("UPDATE videos SET status = 'ready' WHERE id = $1::bigint", draft);
        const std::string rows =
            "SELECT string_agg(id || ':' || COALESCE(added_at::text, 'none') || ':' "
            "|| COALESCE(category_id::text, 'none') || ':' || updated_at, ',' ORDER BY id) FROM videos";
        const std::string before = transaction.RunSqlStatementReturningOneValue(rows);
        migrations[3].apply(transaction);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(rows), before);
        EXPECT_EQ(addedAt(onTheSite), "42");
        EXPECT_EQ(addedAt(draft), "none");
        EXPECT_EQ(LibrarySchema(transaction), asNew);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_categories"), "1");
    });
}

// Every column, index and constraint of the two tables 0005 makes, as text.
std::string TranscriptSchema(Transaction& transaction) {
    const std::string tables = "('video_transcript_lines', 'video_search_totals')";
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT (SELECT string_agg(table_name || '.' || column_name || ':' || data_type || ':' "
        "|| is_nullable, ',' ORDER BY table_name, column_name) FROM information_schema.columns "
        "WHERE table_schema = current_schema() AND table_name IN " + tables + ") || ' ' || "
        "(SELECT string_agg(indexdef, ',' ORDER BY indexname) FROM pg_indexes "
        "WHERE schemaname = current_schema() AND tablename IN " + tables + ") || ' ' || "
        "(SELECT string_agg(conname, ',' ORDER BY conname) FROM pg_constraint c "
        "JOIN pg_class t ON t.oid = c.conrelid WHERE t.relname IN " + tables + ")");
}

TEST(VideoMigrationsTest, TranscriptsReachADatabaseMadeBeforeThemAndASecondRunChangesNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMigrationsTranscripts", [&](Transaction& transaction) {
        const std::vector<Migration> migrations = BuildVideoMigrations();
        ASSERT_EQ(migrations.size(), 5u);
        EXPECT_EQ(migrations[4].id, "honuware_video/0005_video_transcripts");
        // What a new database has, to compare with.
        CreateVideoTables(transaction, ComposedInfo());
        const std::string asNew = TranscriptSchema(transaction);
        EXPECT_NE(asNew.find("video_transcript_lines_words_index"), std::string::npos) << asNew;

        DbOps::DropTable(transaction, "video_transcript_lines");
        DbOps::DropTable(transaction, "video_search_totals");
        ASSERT_FALSE(DbMeta::FindMissingSchema(transaction, ComposedInfo()).Empty());
        migrations[4].apply(transaction);
        const DbMeta::MissingSchema missing =
            DbMeta::FindMissingSchema(transaction, ComposedInfo());
        EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
        EXPECT_EQ(TranscriptSchema(transaction), asNew);

        // Twice changes nothing: not the schema, and not a row.
        const std::string owner = std::to_string(
            testDb.AddPerson(transaction, "transcript-owner@example.com", "T", "O", "hash"));
        transaction.RunSqlStatement(
            "WITH video AS (INSERT INTO videos (title, owner_person_id) VALUES ('Class', $1::bigint) "
            "RETURNING id) INSERT INTO video_transcript_lines "
            "(video_id, language, start_ms, end_ms, words) SELECT id, 'en', 10, 20, 'Hollow body' "
            "FROM video", owner);
        transaction.RunSqlStatement(
            "INSERT INTO video_search_totals (day, words, search_count) "
            "VALUES ('2026-12-24', 'wrists', 7)");
        const std::string rows =
            "SELECT (SELECT string_agg(l::text, ';') FROM video_transcript_lines l) "
            "|| (SELECT string_agg(t::text, ';') FROM video_search_totals t)";
        const std::string before = transaction.RunSqlStatementReturningOneValue(rows);
        EXPECT_NE(before.find("Hollow body"), std::string::npos) << before;
        migrations[4].apply(transaction);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(rows), before);
        EXPECT_EQ(TranscriptSchema(transaction), asNew);
    });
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
        ASSERT_EQ(migrations.size(), 5u);
        EXPECT_EQ(migrations[1].id, "honuware_video/0002_video_templates");
        EXPECT_EQ(migrations[2].id, "honuware_video/0003_video_chapters");
        migrations[0].apply(transaction);
        MakeItADatabaseFromBeforeFindingVideos(transaction);
        for (const char* table : { "video_chapters", "chapter_kinds", "video_templates" }) {
            DbOps::DropTable(transaction, table);
        }

        migrations[1].apply(transaction);
        migrations[2].apply(transaction);
        migrations[3].apply(transaction);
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
