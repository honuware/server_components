#include "business_logic/migration/video_migrations.h"

#include <set>
#include <string>

#include "business_logic/create_video_tables.h"
#include "business_logic/migration/migration_namespace.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_video_tables.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/schema/database_info.h"

namespace Migration {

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
                std::set<std::string, std::less<>> present;
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    present.insert(table);
                }
                // The DDL generator types a foreign key from its parent's
                // column, so the framework's tables are described too.
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeFrameworkTables(databaseInfo);
                DbSchema::MakeVideoTables(databaseInfo);
                for (std::string_view table : VideoTableCreationOrder()) {
                    if (present.count(table) == 0) {
                        DbOps::CreateTable(transaction, databaseInfo, table);
                    }
                }
                DbSchema::CreateVideoSourcesIndexes(transaction);
                DbSchema::CreateVideoShareLinksIndexes(transaction);
                PopulateVideoSeedData(transaction);
                PopulateVideoAdminMetadata(transaction);
            },
        },
    };
}

}  // namespace Migration
