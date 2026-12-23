#pragma once

#include <string_view>
#include <vector>

#include "business_logic/migration/migration_runner.h"

namespace Migration {

// The live component's own namespace in schema_migrations.
inline constexpr std::string_view kLiveMigrationNamespace = "honuware_live";

// The live component's migration stream. An app that uses live sessions puts it in
// its BuildAllMigrations, after the video stream and before its own.
//
// The next one is "0004_...", built with NamespacedMigrationId. Each must be safe on
// a new database, which already has everything and an empty schema_migrations.
std::vector<Migration> BuildLiveMigrations();

}  // namespace Migration
