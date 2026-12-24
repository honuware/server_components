#include "business_logic/migration/live_migrations.h"

#include <set>
#include <string>

#include "business_logic/create_live_tables.h"
#include "business_logic/migration/migration_namespace.h"
#include "db_schema/live_participants.h"
#include "db_schema/live_sessions.h"
#include "db_schema/live_signals.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_live_tables.h"
#include "db_schema/make_video_tables.h"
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
    // tables below these are described too.
    DbSchema::DatabaseInfo databaseInfo("");
    DbSchema::MakeFrameworkTables(databaseInfo);
    DbSchema::MakeVideoTables(databaseInfo);
    DbSchema::MakeLiveTables(databaseInfo);
    for (std::string_view table : tables) {
        if (present.count(table) == 0) {
            DbOps::CreateTable(transaction, databaseInfo, table);
        }
    }
}

}  // namespace

std::vector<Migration> BuildLiveMigrations() {
    return {
        Migration{
            NamespacedMigrationId(kLiveMigrationNamespace, "0001_live_sessions"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction,
                    { DbSchema::kLiveSessionsTable, DbSchema::kLiveSessionPermissionsTable });
            },
        },
        Migration{
            NamespacedMigrationId(kLiveMigrationNamespace, "0002_live_participants"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction, { DbSchema::kLiveParticipantsTable });
            },
        },
        Migration{
            NamespacedMigrationId(kLiveMigrationNamespace, "0003_live_signals"),
            [](Transaction& transaction) {
                CreateMissingTables(transaction,
                    { DbSchema::kLiveSignalsTable, DbSchema::kLiveGuestViewKeysTable });
                DbSchema::CreateLiveSignalsIndexes(transaction);
                PopulateLiveAdminMetadata(transaction);
            },
        },
    };
}

}  // namespace Migration
