#include "business_logic/migration/video_migrations.h"

#include <set>
#include <string>
#include <string_view>

#include "business_logic/create_video_tables.h"
#include "business_logic/migration/migration_namespace.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_video_tables.h"
#include "db_schema/video_chapters.h"
#include "db_schema/video_library.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/video_templates.h"
#include "db_schema/video_transcripts.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/schema/database_info.h"

namespace Migration {

namespace {

// Creates the ones of `tables` the database doesn't have, in the order given.
void CreateMissingTables(
    Transaction& transaction, const std::vector<std::string_view>& tables) {
    std::set<std::string, std::less<>> present;
    for (const std::string& table : DbMeta::ListTables(transaction)) {
        present.insert(table);
    }
    // The DDL generator types a foreign key from its parent's column, so the
    // framework's tables are described too.
    DbSchema::DatabaseInfo databaseInfo("");
    DbSchema::MakeFrameworkTables(databaseInfo);
    DbSchema::MakeVideoTables(databaseInfo);
    for (std::string_view table : tables) {
        if (present.count(table) == 0) {
            DbOps::CreateTable(transaction, databaseInfo, table);
        }
    }
}

}  // namespace

std::vector<Migration> BuildVideoMigrations() {
    return {
        // The whole component, for an app that starts using video on a database
        // that already exists: the tables, their indexes, the manage_videos
        // permission and the admin metadata. Each step adds only what's missing,
        // so a new database (CreateVideoTables made it all) and a second run
        // are both left as they are.
        Migration{
            NamespacedMigrationId(kVideoMigrationNamespace, "0001_video_tables"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction, VideoTableCreationOrder());
                DbSchema::CreateVideoSourcesIndexes(transaction);
                DbSchema::CreateVideoShareLinksIndexes(transaction);
                PopulateVideoSeedData(transaction);
                PopulateVideoAdminMetadata(transaction);
            },
        },
        // The two below are for a database that ran 0001 before their tables
        // existed. Where 0001 runs from now on it makes every table, and these
        // find little left to do.
        Migration{
            NamespacedMigrationId(kVideoMigrationNamespace, "0002_video_templates"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction, { DbSchema::kVideoTemplatesTable });
                DbSchema::CreateVideoTemplatesIndexes(transaction);
            },
        },
        Migration{
            NamespacedMigrationId(kVideoMigrationNamespace, "0003_video_chapters"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction,
                    { DbSchema::kChapterKindsTable, DbSchema::kVideoChaptersTable });
                PopulateChapterKinds(transaction);
            },
        },
        // Finding videos (part 13): categories, instructors, tags, and what each
        // person watched and saved. A database that had videos before gets the
        // tables and the two new columns of `videos`; one that 0001 just made has
        // them all, and a second run finds nothing to do.
        Migration{
            NamespacedMigrationId(kVideoMigrationNamespace, "0004_finding_videos"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction, {
                    DbSchema::kVideoCategoriesTable, DbSchema::kVideoInstructorsTable,
                    DbSchema::kVideoTagsTable, DbSchema::kVideoTagAssignmentsTable,
                    DbSchema::kVideoWatchesTable, DbSchema::kVideoSavesTable,
                    DbSchema::kVideoSavedViewsTable });
                // The column's first appearance is what says a video is from before:
                // only then do the videos on the site get the time they were made.
                // A later run must not date a video that was made ready by hand.
                const bool hadAddedAt = !transaction.RunSqlStatementReturningKeyValueTableArray(
                    "SELECT 1 AS found FROM information_schema.columns "
                    "WHERE table_schema = current_schema() AND table_name = 'videos' "
                    "AND column_name = 'added_at'").empty();
                // The constraint's name is the one the table would have had from
                // the start (fk_<table>_<column>).
                transaction.RunSqlStatement(
                    "ALTER TABLE videos ADD COLUMN IF NOT EXISTS category_id BIGINT "
                    "CONSTRAINT fk_videos_category_id REFERENCES video_categories(id) "
                    "ON DELETE CASCADE, ADD COLUMN IF NOT EXISTS added_at BIGINT");
                if (!hadAddedAt) {
                    transaction.RunSqlStatement(
                        "UPDATE videos SET added_at = created_at "
                        "WHERE added_at IS NULL AND status = 'ready'");
                }
                DbSchema::CreateVideoLibraryIndexes(transaction);
            },
        },
        // What is said in each video, and the searches of it that found nothing.
        Migration{
            NamespacedMigrationId(kVideoMigrationNamespace, "0005_video_transcripts"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction, {
                    DbSchema::kVideoTranscriptLinesTable, DbSchema::kVideoSearchTotalsTable });
                DbSchema::CreateVideoTranscriptIndexes(transaction);
            },
        },
    };
}

}  // namespace Migration
