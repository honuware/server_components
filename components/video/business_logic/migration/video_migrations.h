#pragma once

#include <string_view>
#include <vector>

#include "business_logic/migration/migration_runner.h"

namespace Migration {

// The video component's own namespace in schema_migrations, so its numbers never
// meet the framework's or an app's.
inline constexpr std::string_view kVideoMigrationNamespace = "honuware_video";

// The video component's migration stream. An app that uses video puts it in its
// BuildAllMigrations, after the framework's stream (the tables reference people
// and permissions) and before its own (whose migrations may reference videos).
//
// The next one is "0006_...", built with NamespacedMigrationId. As in the
// framework's stream, each must be safe on a new database, which already has
// everything and an empty schema_migrations.
std::vector<Migration> BuildVideoMigrations();

}  // namespace Migration
