#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/migration/migration_runner.h"   // Migration::Migration / MigrationResult
#include "db_schema/tenant_domains.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/schema/database_info.h"
#include "sql_util/table_helpers/tenants.h"               // TableHelpers::TenantRow
#include "util/secrets/secrets_helper.h"

namespace Tenancy {

// A site's first address.
struct FirstDomain {
    std::string domain;   // as Util::IsDomainName wants it
    std::string dnsMode = std::string(DbSchema::kDnsModeExternal);
    std::string status = std::string(DbSchema::kDomainStatusPendingDns);
    bool isPrimary = false;   // only with status 'active'
};

// The identity + sizing for a tenant to provision. maxConnections <= 0 falls back
// to the tenants column default (1).
struct TenantSpec {
    std::string siteKey;
    std::string databaseName;
    std::string displayName;
    int64_t maxConnections = 1;
    std::optional<FirstDomain> firstDomain;
    // ProvisionTenant only: written into the new site's config_secrets after its
    // seed, over whatever the seed put there, in the order given. A primary first
    // domain's address settings (as SetPrimaryDomain writes them) come before these,
    // or those of the primary that a site remade with `force` already has.
    std::vector<std::pair<std::string, std::string>> settings;
    // The at-rest key the settings are encrypted with. Needed with any of them,
    // address settings included.
    Secrets::SecretsAtRestPtr secretsAtRest;
};

// Whether a new site may have this key: 1 to 63 lower-case letters, digits and
// hyphens, not starting with a hyphen, and not the reserved kSiteFromHost.
bool IsAllowedSiteKey(std::string_view siteKey);

// Result of provisioning: the control-row id + whether this made a site that
// wasn't there before (false when --force re-provisioned a finished tenant,
// keeping its row, even if that took more than one try).
struct ProvisionTenantResult {
    int64_t tenantId = 0;
    bool created = false;
};

// The app-supplied create+populate callable: given a freshly-created empty tenant
// database (helper) and its composed schema, install the schema + seed data.
// knottyyoga passes CreateSchemaAndPopulate (create_database.h); a framework-only
// consumer passes its own equivalent.
using CreatePopulateFn =
    std::function<void(DatabaseHelper, DbSchema::DatabaseInfo)>;

// Stands up a new tenant end to end (tenancy plan Phase 5.2). The CALLER must have
// already ensured the control database exists (EnsureControlDatabase) and pass its
// provider + helper here. Steps:
//   1. Check the spec against the control database and PostgreSQL, changing nothing.
//   2. Write the `tenants` row, with its first domain, as 'provisioning'. Nobody is
//      served from it.
//   3. Create the database, run `createPopulate(tenantHelper, tenantDatabaseInfo)`
//      to install schema + seed data, and write spec.settings.
//   4. Make the row 'active'.
//
// `force` on a finished site keeps its row and domains, and it ends with the status
// it had. Its first domain is only written in step 4, so when its database can't be
// removed (it's in use), the site is left as it was.
//
// If 3 fails, the row stays 'provisioning'; running it again with the same site
// key and database name drops the unfinished database and starts it over. A site
// that was being remade is still remade then, not set up as a new one.
//
// THE ONLY DATABASES THIS DROPS are one a 'provisioning' row names, and, with
// `force` and HONUWARE_ALLOW_DESTRUCTIVE, one that is this site's own or no
// site's. Never the control database, or another site's. Step 2 comes after the
// check that the database isn't there, so a 'provisioning' row never names one
// that somebody else made.
//
// Throws std::runtime_error (std::invalid_argument for a spec that could never
// work) before any change when the site key, database or domain is taken, or the
// setup of the same database is running elsewhere.
ProvisionTenantResult ProvisionTenant(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    const TenantSpec& spec,
    const DbSchema::DatabaseInfo& tenantDatabaseInfo,
    const CreatePopulateFn& createPopulate,
    bool force = false);

// Registers a database that exists already as an active site: writes its `tenants`
// row, and its first domain, and nothing else. It never creates, drops or changes
// the database, so a primary first domain leaves the site's address settings as
// they are, and spec.settings must be empty. Returns the control-row id.
//
// Throws std::runtime_error (std::invalid_argument for a spec that could never
// work) when the database isn't there or has no config_secrets table, or the site
// key, database or domain is registered already.
int64_t RegisterExistingTenant(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    const TenantSpec& spec);

// Makes one of a site's active domains its primary address, and sets the site's
// own website_address (the bare host, which sign-in cookies use as their Domain)
// and website_address_login ("https://<host>/") to match.
//
// The two databases can't share a transaction. The site's settings are written
// first, so if it stops half way, running it again finishes the change. Throws
// std::runtime_error, having changed nothing, when the site is unknown or
// unfinished, or the domain isn't an active one of its own.
void SetPrimaryDomain(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    std::string_view siteKey,
    std::string_view domain,
    Secrets::SecretsAtRestPtr secretsAtRest);

// Result of a multi-tenant migration run.
struct MigrateAllTenantsResult {
    std::vector<std::string> migratedSiteKeys;   // active tenants migrated, in order
};

// The per-tenant apply step, injectable so the iteration/abort logic is testable
// without touching real databases. Prod binds it to a real MigrationRunner over
// the tenant's own provider (MakeProductionTenantMigrateFn).
using TenantMigrateFn =
    std::function<Migration::MigrationResult(const TableHelpers::TenantRow&)>;

// Applies migrations to EVERY active tenant (tenancy plan Phase 5.3): iterates
// Tenants::ListActive from the control DB and calls `migrateTenant` for each, in
// id order. Aborts on the FIRST tenant failure (Q6) — whatever `migrateTenant`
// throws (e.g. Migration::MigrationFailure) propagates, and no later tenant is
// touched. Already-migrated tenants are skipped by the runner via each tenant's
// schema_migrations, so re-runs are safe.
MigrateAllTenantsResult MigrateAllTenants(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    const TenantMigrateFn& migrateTenant);

// The production per-tenant migrate step: opens a real per-tenant provider over
// the tenant's own database and applies `tenantMigrations` via a MigrationRunner.
// The composed (namespaced framework++app) list is idempotent, so it is safe to
// apply to every tenant.
TenantMigrateFn MakeProductionTenantMigrateFn(
    const std::vector<Migration::Migration>& tenantMigrations);

}  // namespace Tenancy
