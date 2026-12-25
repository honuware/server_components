#include "provisioning.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/tenancy/tenant_header.h"
#include "db_schema/tenant_domains.h"
#include "db_schema/tenants.h"
#include "sql_util/database_access/database_util.h"
#include "sql_util/database_access/production_transaction_provider.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "util/destructive_guard.h"
#include "util/domain_name.h"
#include "util/logging.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"

namespace Tenancy {
namespace {

using Settings = std::vector<std::pair<std::string, std::string>>;

bool IsLowerLetterOrDigit(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

void CheckSiteKey(const std::string& siteKey) {
    if (!IsAllowedSiteKey(siteKey)) {
        throw std::invalid_argument("Site key '" + siteKey +
            "' can't be used: 1 to 63 lower-case letters, digits and hyphens, not starting "
            "with a hyphen, and not '" + std::string(kSiteFromHost) + "'");
    }
}

// PostgreSQL folds an unquoted name to lower case, and CREATE and DROP DATABASE
// here don't quote. A name with a capital would be looked for as one database and
// dropped as another, so only names that mean themselves are made.
void CheckNewDatabaseName(const std::string& name) {
    const bool usable = !name.empty() && name.size() <= 63 &&
        (name.front() < '0' || name.front() > '9') &&
        std::all_of(name.begin(), name.end(),
            [](char c) { return c == '_' || IsLowerLetterOrDigit(c); });
    if (!usable) {
        throw std::invalid_argument("Database name '" + name +
            "' can't be used: 1 to 63 lower-case letters, digits and underscores, not "
            "starting with a digit");
    }
}

// A database somebody else made may have any name that is safe in a connection
// string.
void CheckExistingDatabaseName(const std::string& name) {
    const bool usable = !name.empty() && name.size() <= 63 &&
        std::all_of(name.begin(), name.end(), [](char c) {
            return c == '_' || c == '-' || IsLowerLetterOrDigit(c) || (c >= 'A' && c <= 'Z');
        });
    if (!usable) {
        throw std::invalid_argument("Database name '" + name + "' can't be used");
    }
}

void CheckFirstDomain(const std::optional<FirstDomain>& first) {
    if (!first) {
        return;
    }
    if (!Util::IsDomainName(first->domain)) {
        throw std::invalid_argument("'" + first->domain +
            "' isn't a domain: give it in lower case, with no scheme, port, path or trailing dot");
    }
    if (first->isPrimary && first->status != DbSchema::kDomainStatusActive) {
        throw std::invalid_argument(
            "Domain '" + first->domain + "' can't be the primary before it's active");
    }
}

// What a site whose address is `domain` has in its config_secrets.
Settings AddressSettings(std::string_view domain) {
    return {
        {std::string(Secrets::kWebsiteAddress), std::string(domain)},
        {std::string(Secrets::kWebsiteAddressLogin), "https://" + std::string(domain) + "/"},
    };
}

void WriteSettings(DatabaseHelper siteDatabase, const Settings& settings,
    const Secrets::SecretsAtRestPtr& secretsAtRest) {
    const Secrets::SecretsHelperPtr secrets =
        Secrets::MakeSecretsHelper(siteDatabase, secretsAtRest);
    siteDatabase.RunInTransaction("Tenancy.WriteSettings", [&](Transaction& transaction) {
        for (const auto& [name, value] : settings) {
            secrets->AddSecret(transaction, name, value);
        }
    });
}

bool DatabaseExists(DatabaseHelper& noDatabaseHelper, const std::string& name) {
    bool exists = false;
    noDatabaseHelper.RunInTransaction("Tenancy.databaseExists", [&](Transaction& transaction) {
        exists = transaction.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM pg_database WHERE datname = $1", name) != "0";
    });
    return exists;
}

// Two setups of one database at once would each drop the other's. The lock is the
// connection's, and goes with `noDatabaseHelper`, however the setup ends.
void LockSetup(DatabaseHelper& noDatabaseHelper, const std::string& databaseName) {
    noDatabaseHelper.RunInTransaction("Tenancy.lockSetup", [&](Transaction& transaction) {
        if (transaction.RunSqlStatementReturningOneValue(
                "SELECT pg_try_advisory_lock(hashtext($1))",
                "honuware_provision:" + databaseName) != "t") {
            throw std::runtime_error(
                "Database '" + databaseName + "' is being set up by another program");
        }
    });
}

// Adds the site's first domain, or brings the one it has up to the spec.
void SaveFirstDomain(Transaction& transaction, DatabaseHelper controlDatabaseHelper,
    int64_t tenantId, const FirstDomain& first) {
    TableHelpers::TenantDomains domains(controlDatabaseHelper);
    const std::optional<TableHelpers::TenantDomainRow> existing =
        domains.LookupByDomain(transaction, first.domain);
    int64_t id = 0;
    if (existing) {
        id = existing->id;
        domains.SetStatus(transaction, id, first.status);
    } else {
        TableHelpers::TenantDomainRow row;
        row.tenantId = tenantId;
        row.domain = first.domain;
        row.dnsMode = first.dnsMode;
        row.status = first.status;
        id = domains.Insert(transaction, row);
    }
    if (first.isPrimary) {
        domains.SetPrimary(transaction, id);
    }
}

// Throws when another site has the domain. `tenantId` is 0 for a new site.
void CheckDomainIsFree(Transaction& transaction, DatabaseHelper controlDatabaseHelper,
    const std::optional<FirstDomain>& first, int64_t tenantId) {
    if (!first) {
        return;
    }
    const std::optional<TableHelpers::TenantDomainRow> taken =
        TableHelpers::TenantDomains(controlDatabaseHelper)
            .LookupByDomain(transaction, first->domain);
    if (taken && taken->tenantId != tenantId) {
        throw std::runtime_error("Domain '" + first->domain + "' is another site's already");
    }
}

std::optional<std::string> PrimaryDomainOf(
    Transaction& transaction, DatabaseHelper controlDatabaseHelper, int64_t tenantId) {
    for (const TableHelpers::TenantDomainRow& row :
         TableHelpers::TenantDomains(controlDatabaseHelper).ListByTenant(transaction, tenantId)) {
        if (row.isPrimary) {
            return row.domain;
        }
    }
    return std::nullopt;
}

TableHelpers::TenantRow RowFromSpec(const TenantSpec& spec, std::string_view status) {
    TableHelpers::TenantRow row;
    row.siteKey = spec.siteKey;
    row.databaseName = spec.databaseName;
    row.displayName = spec.displayName;
    row.status = std::string(status);
    row.maxConnections = spec.maxConnections > 0 ? spec.maxConnections : 1;
    return row;
}

// The site's row as it is before the setup; empty for a new one. Throws when the
// spec's key or database is one this setup must not touch.
std::optional<TableHelpers::TenantRow> FindOwnRow(Transaction& transaction,
    DatabaseHelper controlDatabaseHelper, const TenantSpec& spec, bool force) {
    const TableHelpers::Tenants tenants(controlDatabaseHelper);
    const std::optional<TableHelpers::TenantRow> own =
        tenants.LookupBySiteKey(transaction, spec.siteKey);
    if (own && own->databaseName != spec.databaseName) {
        throw std::runtime_error("ProvisionTenant: site_key '" + spec.siteKey +
            "' already exists, with database '" + own->databaseName + "', not '" +
            spec.databaseName + "'");
    }
    if (own && own->status != DbSchema::kTenantStatusProvisioning && !force) {
        throw std::runtime_error("ProvisionTenant: site_key '" + spec.siteKey +
            "' already exists, and its database '" + own->databaseName + "' is " + own->status +
            " (pass --force to recreate)");
    }
    const std::optional<TableHelpers::TenantRow> holder =
        tenants.LookupByDatabaseName(transaction, spec.databaseName);
    if (holder && holder->siteKey != spec.siteKey) {
        throw std::runtime_error("ProvisionTenant: database '" + spec.databaseName +
            "' is site '" + holder->siteKey + "''s");
    }
    CheckDomainIsFree(transaction, controlDatabaseHelper, spec.firstDomain, own ? own->id : 0);
    return own;
}

}  // namespace

bool IsAllowedSiteKey(std::string_view siteKey) {
    return !siteKey.empty() && siteKey.size() <= 63 && siteKey.front() != '-' &&
        siteKey != kSiteFromHost &&
        std::all_of(siteKey.begin(), siteKey.end(),
            [](char c) { return c == '-' || IsLowerLetterOrDigit(c); });
}

ProvisionTenantResult ProvisionTenant(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    const TenantSpec& spec,
    const DbSchema::DatabaseInfo& tenantDatabaseInfo,
    const CreatePopulateFn& createPopulate,
    bool force) {
    // 1. Every check, before anything is changed.
    CheckSiteKey(spec.siteKey);
    CheckNewDatabaseName(spec.databaseName);
    CheckFirstDomain(spec.firstDomain);
    if (spec.databaseName == controlDatabaseHelper.GetDatabaseName()) {
        throw std::invalid_argument(
            "ProvisionTenant: '" + spec.databaseName + "' is the control database");
    }
    std::optional<TableHelpers::TenantRow> own;
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        own = FindOwnRow(transaction, controlDatabaseHelper, spec, force);
    });
    DatabaseHelper noDatabaseHelper = MakeNoDatabaseHelper();
    LockSetup(noDatabaseHelper, spec.databaseName);
    // Again, now that no other setup can change it.
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        own = FindOwnRow(transaction, controlDatabaseHelper, spec, force);
    });
    const bool unfinished = own && own->status == DbSchema::kTenantStatusProvisioning;
    // A site that was finished once stays the site it was, however many tries it
    // takes: it keeps its row and its domains, and ends with the status it had.
    const bool remade = own && (!unfinished || !own->statusBeforeSetup.empty());
    const std::string finalStatus = !remade ? std::string(DbSchema::kTenantStatusActive)
        : unfinished ? own->statusBeforeSetup : own->status;
    std::optional<std::string> primary;
    if (spec.firstDomain && spec.firstDomain->isPrimary) {
        primary = spec.firstDomain->domain;
    } else if (remade) {
        controlProvider->RunInTransaction([&](Transaction& transaction) {
            primary = PrimaryDomainOf(transaction, controlDatabaseHelper, own->id);
        });
    }
    Settings settings;
    if (primary) {
        settings = AddressSettings(*primary);
    }
    settings.insert(settings.end(), spec.settings.begin(), spec.settings.end());
    if (!settings.empty() && !spec.secretsAtRest) {
        throw std::invalid_argument(
            "ProvisionTenant: a site's settings can't be written without the at-rest key");
    }
    const bool databaseExists = DatabaseExists(noDatabaseHelper, spec.databaseName);
    if (databaseExists && !unfinished) {
        if (!force) {
            throw std::runtime_error("ProvisionTenant: database '" + spec.databaseName +
                "' already exists, and isn't an unfinished site's");
        }
        // Dropping a live tenant database is destructive — gate it.
        EnsureDestructiveAllowed();
    }

    // 2. From here until step 4 the row says the database is unfinished, so a
    //    failure can be run again and nobody is served from it.
    ProvisionTenantResult result;
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        TableHelpers::Tenants tenants(controlDatabaseHelper);
        if (!own) {
            result.tenantId = tenants.Insert(
                transaction, RowFromSpec(spec, DbSchema::kTenantStatusProvisioning));
        } else {
            result.tenantId = own->id;
            tenants.BeginSetup(transaction, spec.siteKey);
        }
        if (own && !remade) {
            // It starts over, with what's asked for this time.
            tenants.SetDisplayName(transaction, spec.siteKey, spec.displayName);
            tenants.SetMaxConnections(transaction, spec.siteKey,
                spec.maxConnections > 0 ? spec.maxConnections : 1);
            TableHelpers::TenantDomains(controlDatabaseHelper)
                .DeleteForProvisioningTenant(transaction, result.tenantId);
        }
        // One being remade keeps the domains it has until step 4: its database may
        // yet turn out to be in use, and then it goes on as it was.
        if (spec.firstDomain && !remade) {
            SaveFirstDomain(
                transaction, controlDatabaseHelper, result.tenantId, *spec.firstDomain);
        }
    });

    // 3. The database, its schema and seed, then its settings.
    try {
        noDatabaseHelper.RunInTransaction(
            "ProvisionTenant.createDatabase", [&](Transaction& transaction) {
                if (databaseExists) {
                    DbUtil::RemoveAndCreateDatabase(transaction, spec.databaseName);
                } else {
                    DbUtil::MakeDatabase(transaction, spec.databaseName);
                }
            });
    } catch (...) {
        // We made no database, so no row may go on calling one unfinished: running
        // this again would drop it. It may be one somebody else just made, or a
        // forced site's own, still there because it's in use.
        if (own && !unfinished) {
            controlProvider->RunInTransaction([&](Transaction& transaction) {
                TableHelpers::Tenants(controlDatabaseHelper)
                    .FinishSetup(transaction, spec.siteKey, finalStatus);
            });
        } else if (!own) {
            controlProvider->RunInTransaction([&](Transaction& transaction) {
                TableHelpers::TenantDomains(controlDatabaseHelper)
                    .DeleteForProvisioningTenant(transaction, result.tenantId);
                TableHelpers::Tenants(controlDatabaseHelper)
                    .DeleteProvisioning(transaction, result.tenantId);
            });
        }
        throw;
    }
    {
        DatabaseHelper tenantHelper = MakeNamedDatabaseHelper(spec.databaseName);
        createPopulate(tenantHelper, tenantDatabaseInfo);
        if (!settings.empty()) {
            WriteSettings(tenantHelper, settings, spec.secretsAtRest);
        }
    }

    // 4. Finished. A remade one goes back to the status it had: remaking a
    //    suspended site doesn't open it.
    result.created = !remade;
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        if (spec.firstDomain && remade) {
            // Another site may have taken it since step 1.
            CheckDomainIsFree(transaction, controlDatabaseHelper, spec.firstDomain, own->id);
            SaveFirstDomain(
                transaction, controlDatabaseHelper, result.tenantId, *spec.firstDomain);
        }
        TableHelpers::Tenants(controlDatabaseHelper)
            .FinishSetup(transaction, spec.siteKey, finalStatus);
    });

    LogInfo() << "[provision_tenant] event=done site=" << spec.siteKey
              << " db=" << spec.databaseName << " tenant_id=" << result.tenantId
              << " created=" << (result.created ? "true" : "false") << "\n";
    return result;
}

int64_t RegisterExistingTenant(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    const TenantSpec& spec) {
    CheckSiteKey(spec.siteKey);
    CheckExistingDatabaseName(spec.databaseName);
    CheckFirstDomain(spec.firstDomain);
    if (!spec.settings.empty()) {
        throw std::invalid_argument(
            "RegisterExistingTenant: it never changes the database, so it takes no settings");
    }

    const auto checkIsFree = [&](Transaction& transaction) {
        const TableHelpers::Tenants tenants(controlDatabaseHelper);
        if (tenants.LookupBySiteKey(transaction, spec.siteKey)) {
            throw std::runtime_error(
                "RegisterExistingTenant: site_key '" + spec.siteKey + "' already exists");
        }
        if (const auto holder = tenants.LookupByDatabaseName(transaction, spec.databaseName)) {
            throw std::runtime_error("RegisterExistingTenant: database '" + spec.databaseName +
                "' is registered already, as site '" + holder->siteKey + "'");
        }
        CheckDomainIsFree(transaction, controlDatabaseHelper, spec.firstDomain, 0);
    };
    controlProvider->RunInTransaction(checkIsFree);

    DatabaseHelper noDatabaseHelper = MakeNoDatabaseHelper();
    if (!DatabaseExists(noDatabaseHelper, spec.databaseName)) {
        throw std::runtime_error(
            "RegisterExistingTenant: there is no database '" + spec.databaseName + "'");
    }
    bool isASites = false;
    MakeNamedDatabaseHelper(spec.databaseName).RunInTransaction(
        "RegisterExistingTenant.check", [&](Transaction& transaction) {
            // PostgreSQL itself then refuses any change to it.
            transaction.RunSqlStatement("SET TRANSACTION READ ONLY");
            isASites = transaction.RunSqlStatementReturningOneValue(
                "SELECT to_regclass('config_secrets') IS NOT NULL") == "t";
        });
    if (!isASites) {
        throw std::runtime_error("RegisterExistingTenant: database '" + spec.databaseName +
            "' has no config_secrets table, so it isn't a site's");
    }

    int64_t tenantId = 0;
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        checkIsFree(transaction);
        tenantId = TableHelpers::Tenants(controlDatabaseHelper)
            .Insert(transaction, RowFromSpec(spec, DbSchema::kTenantStatusActive));
        if (spec.firstDomain) {
            SaveFirstDomain(transaction, controlDatabaseHelper, tenantId, *spec.firstDomain);
        }
    });
    LogInfo() << "[register_tenant] event=done site=" << spec.siteKey
              << " db=" << spec.databaseName << " tenant_id=" << tenantId << "\n";
    return tenantId;
}

void SetPrimaryDomain(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    std::string_view siteKey,
    std::string_view domain,
    Secrets::SecretsAtRestPtr secretsAtRest) {
    if (!secretsAtRest) {
        throw std::invalid_argument(
            "SetPrimaryDomain: a site's settings can't be written without the at-rest key");
    }
    const std::string name(domain);
    std::string databaseName;
    int64_t domainId = 0;
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        const std::optional<TableHelpers::TenantRow> site =
            TableHelpers::Tenants(controlDatabaseHelper).LookupBySiteKey(transaction, siteKey);
        if (!site || site->status == DbSchema::kTenantStatusProvisioning) {
            throw std::runtime_error("SetPrimaryDomain: site '" + std::string(siteKey) +
                (site ? "' isn't set up yet" : "' isn't there"));
        }
        const std::optional<TableHelpers::TenantDomainRow> row =
            TableHelpers::TenantDomains(controlDatabaseHelper).LookupByDomain(transaction, name);
        if (!row || row->tenantId != site->id) {
            throw std::runtime_error("SetPrimaryDomain: '" + name + "' isn't one of site '" +
                site->siteKey + "''s domains");
        }
        if (row->status != DbSchema::kDomainStatusActive) {
            throw std::runtime_error("SetPrimaryDomain: domain '" + name + "' is " + row->status +
                ": only an active one can be the primary");
        }
        databaseName = site->databaseName;
        domainId = row->id;
    });

    WriteSettings(MakeNamedDatabaseHelper(databaseName), AddressSettings(name), secretsAtRest);

    controlProvider->RunInTransaction([&](Transaction& transaction) {
        TableHelpers::TenantDomains(controlDatabaseHelper).SetPrimary(transaction, domainId);
    });
    LogInfo() << "[set_primary_domain] event=done site=" << siteKey << " domain=" << name << "\n";
}

MigrateAllTenantsResult MigrateAllTenants(
    TransactionProviderPtr controlProvider,
    DatabaseHelper controlDatabaseHelper,
    const TenantMigrateFn& migrateTenant) {
    std::vector<TableHelpers::TenantRow> activeTenants;
    controlProvider->RunInTransaction([&](Transaction& transaction) {
        TableHelpers::Tenants tenants(controlDatabaseHelper);
        activeTenants = tenants.ListActive(transaction);
    });

    MigrateAllTenantsResult result;
    for (const TableHelpers::TenantRow& tenant : activeTenants) {
        LogInfo() << "[migrate_tenants] event=start site=" << tenant.siteKey
                  << " db=" << tenant.databaseName << "\n";
        // Aborts the whole run on the first tenant failure (Q6): whatever
        // migrateTenant throws propagates out, and no later tenant is touched.
        Migration::MigrationResult migrationResult = migrateTenant(tenant);
        LogInfo() << "[migrate_tenants] event=done site=" << tenant.siteKey
                  << " applied=" << migrationResult.applied.size()
                  << " skipped=" << migrationResult.skipped.size() << "\n";
        result.migratedSiteKeys.push_back(tenant.siteKey);
    }
    return result;
}

TenantMigrateFn MakeProductionTenantMigrateFn(
    const std::vector<Migration::Migration>& tenantMigrations) {
    return [tenantMigrations](const TableHelpers::TenantRow& tenant) {
        DatabaseHelper tenantHelper =
            MakeNamedDatabaseHelper(tenant.databaseName);
        TransactionProviderPtr tenantProvider =
            MakeProductionTransactionProvider(tenantHelper);
        Migration::MigrationRunner runner(tenantHelper);
        return runner.ApplyPending(*tenantProvider, tenantMigrations);
    };
}

}  // namespace Tenancy
