#pragma once

#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

// The live halves of an app's create_database, called after the video ones. An app
// that calls none of them has no live tables.

// The tables CreateLiveTables builds, in foreign-key order. Exposed so a test can
// compare it with MakeLiveTables.
const std::vector<std::string_view>& LiveTableCreationOrder();

// Drops and creates the live tables and their indexes. `databaseInfo` must hold the
// framework's tables, the video ones and these. For a new database only: an
// existing one gets them from Migration::BuildLiveMigrations().
void CreateLiveTables(Transaction& transaction, DbSchema::DatabaseInfo databaseInfo);

// What the admin tables are told about the live ones: that a guest-view key's hash
// and a mailbox message are redacted. No live table is listed there at all
// (db_schema/live_sessions.h says why); this is the second lock on the door. Adds
// only what's missing, so it is safe to run twice.
void PopulateLiveAdminMetadata(Transaction& transaction);
