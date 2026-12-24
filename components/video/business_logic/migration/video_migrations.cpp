#include "business_logic/migration/video_migrations.h"

#include <set>
#include <string>
#include <string_view>

#include "business_logic/create_video_tables.h"
#include "business_logic/migration/migration_namespace.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_video_tables.h"
#include "db_schema/video_chapters.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/video_templates.h"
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
    };
}

}  // namespace Migration
