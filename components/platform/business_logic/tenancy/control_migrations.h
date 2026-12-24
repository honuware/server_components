#pragma once

#include <string_view>
#include <vector>

#include "business_logic/migration/migration_runner.h"

namespace Tenancy {

// The control database's own migration stream. It never mixes with the ones the
// sites' databases run ("honuware/", "app/"): a site must not get a control
// table, nor the control database a site's.
inline constexpr std::string_view kControlMigrationNamespace = "control";

// Every change to a control database made before now, oldest first. Applied by
// EnsureControlDatabase, which records each in the control database's
// schema_migrations. A new control table needs its migration here as well as its
// place in MakeControlDatabaseInfo.
std::vector<Migration::Migration> BuildControlMigrations();

}  // namespace Tenancy
