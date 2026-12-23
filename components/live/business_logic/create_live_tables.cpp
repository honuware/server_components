#include "business_logic/create_live_tables.h"

#include <string>
#include <utility>

#include "db_schema/live_participants.h"
#include "db_schema/live_sessions.h"
#include "db_schema/live_signals.h"
#include "sql_util/database_access/db_and_table_operations.h"

const std::vector<std::string_view>& LiveTableCreationOrder() {
    static const std::vector<std::string_view> tables = {
        DbSchema::kLiveSessionsTable,
        DbSchema::kLiveSessionPermissionsTable,
        DbSchema::kLiveParticipantsTable,
        DbSchema::kLiveSignalsTable,
        DbSchema::kLiveGuestViewKeysTable,
    };
    return tables;
}

void CreateLiveTables(Transaction& transaction, DbSchema::DatabaseInfo databaseInfo) {
    for (std::string_view table : LiveTableCreationOrder()) {
        DbOps::DropIfExistsAndCreateTable(transaction, databaseInfo, table);
    }
    DbSchema::CreateLiveSignalsIndexes(transaction);
}

void PopulateLiveAdminMetadata(Transaction& transaction) {
    const std::vector<std::pair<std::string_view, std::string_view>> redacted = {
        { DbSchema::kLiveGuestViewKeysTable, DbSchema::kLiveGuestViewKeysKeyHash },
        { DbSchema::kLiveSignalsTable, DbSchema::kLiveSignalsBody },
    };
    for (const auto& [table, column] : redacted) {
        transaction.RunSqlStatement(
            "INSERT INTO admin_column_redactions (table_name, column_name) "
            "SELECT $1::text, $2::text WHERE NOT EXISTS (SELECT 1 FROM admin_column_redactions "
            "WHERE table_name = $1::text AND column_name = $2::text)",
            std::string(table), std::string(column));
    }
}
