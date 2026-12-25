#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// One row of the control database's `tenants` table.
struct TenantRow {
    int64_t id = 0;
    std::string siteKey;
    std::string databaseName;
    std::string displayName;
    std::string status;          // 'active' / 'suspended' / 'provisioning'
    int64_t maxConnections = 1;
    // Set only while a finished site is being remade: the status it goes back to.
    std::string statusBeforeSetup;
};

// CRUD over the `tenants` control table. Constructed with the CONTROL database's
// DatabaseHelper; every method takes the active Transaction.
class Tenants {
public:
    explicit Tenants(DatabaseHelper databaseHelper);
    Tenants(const Tenants&) = default;
    Tenants& operator=(const Tenants&) = default;
    ~Tenants() = default;

    // Inserts a new tenant and returns its generated BIGSERIAL id. When `status`
    // is empty or `maxConnections` is <= 0 the column defaults ('active' / 1)
    // apply. Throws on a duplicate site_key / database_name (UNIQUE).
    int64_t Insert(Transaction& transaction, const TenantRow& row);

    // Deletes a tenant whose setup never finished. A row with any other status is
    // left alone. Its domains must be deleted first.
    void DeleteProvisioning(Transaction& transaction, int64_t id);

    // Looks up a tenant by site key regardless of status (so callers can tell a
    // suspended tenant from an unknown one). Empty when the site key is unknown.
    std::optional<TenantRow> LookupBySiteKey(
        Transaction& transaction, std::string_view siteKey) const;

    std::optional<TenantRow> LookupById(Transaction& transaction, int64_t id) const;

    // The tenant whose database this is, whatever its status. Empty when no row
    // names the database.
    std::optional<TenantRow> LookupByDatabaseName(
        Transaction& transaction, std::string_view databaseName) const;

    // Every tenant, whatever its status, ordered by id ascending.
    std::vector<TenantRow> ListAll(Transaction& transaction) const;

    // All tenants whose status is 'active', ordered by id ascending.
    std::vector<TenantRow> ListActive(Transaction& transaction) const;

    // Sets a tenant's status by site key (also bumps updated_us).
    void SetStatus(
        Transaction& transaction, std::string_view siteKey, std::string_view status);

    // Makes a tenant 'provisioning', keeping the status it had in statusBeforeSetup.
    // One that is 'provisioning' already stays as it is.
    void BeginSetup(Transaction& transaction, std::string_view siteKey);
    // Sets the status a setup ends with, and clears statusBeforeSetup.
    void FinishSetup(
        Transaction& transaction, std::string_view siteKey, std::string_view status);

    // Set a tenant's display name, or its connection bound, by site key (each also
    // bumps updated_us). SetMaxConnections throws std::invalid_argument below 1.
    void SetDisplayName(
        Transaction& transaction, std::string_view siteKey, std::string_view displayName);
    void SetMaxConnections(
        Transaction& transaction, std::string_view siteKey, int64_t maxConnections);

private:
    void SetColumn(Transaction& transaction, std::string_view siteKey,
        std::string_view column, std::string_view value);

    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
