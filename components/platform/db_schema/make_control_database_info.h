#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

// Assembles the schema for the control database (default name honuware_control):
// the `tenants` registry, the `tenant_domains` each site answers at, the
// `site_jobs` (with their events) that set sites up, who may open the
// platform's console (operator_codes.h), when support opened a client's site
// (support_access.h), each site's nightly totals (site_daily_totals.h), and
// `schema_migrations` for the control DB's own evolution, and nothing else.
// It describes a control database as it is NOW: one made earlier gets there by
// Tenancy::BuildControlMigrations, so a change here needs a migration there. Deliberately separate from MakeFrameworkTables —
// a tenant database must not carry a `tenants` table, and the control database
// must not carry the framework's business tables.
DatabaseInfo MakeControlDatabaseInfo(std::string_view controlDatabaseName);

}  // namespace DbSchema
