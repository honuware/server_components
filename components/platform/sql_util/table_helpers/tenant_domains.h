#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace TableHelpers {

// One row of the control database's `tenant_domains` table.
struct TenantDomainRow {
    int64_t id = 0;
    int64_t tenantId = 0;
    std::string domain;
    bool isPrimary = false;
    std::string dnsMode;       // empty on Insert: the column's default, 'external'
    std::string status;        // empty on Insert: the column's default, 'pending_dns'
    std::string statusDetail;
};

// CRUD over the `tenant_domains` control table. Constructed with the CONTROL
// database's DatabaseHelper; every method takes the active Transaction.
class TenantDomains {
public:
    explicit TenantDomains(DatabaseHelper databaseHelper);
    TenantDomains(const TenantDomains&) = default;
    TenantDomains& operator=(const TenantDomains&) = default;
    ~TenantDomains() = default;

    // Inserts a domain and returns its id. Throws std::invalid_argument when the
    // domain isn't written as Util::IsDomainName wants it, or when it's primary
    // and not active; and on a domain any site already has (UNIQUE).
    int64_t Insert(Transaction& transaction, const TenantDomainRow& row);

    // The row for a domain, whatever its status. Empty when no site has it.
    std::optional<TenantDomainRow> LookupByDomain(
        Transaction& transaction, std::string_view domain) const;

    // A site's domains, in the order they were added.
    std::vector<TenantDomainRow> ListByTenant(Transaction& transaction, int64_t tenantId) const;

    // The site's primary domain, when it has one that is active.
    std::optional<TenantDomainRow> ActivePrimary(Transaction& transaction, int64_t tenantId) const;

    // Sets a domain's status and its detail (also bumps updated_us). Throws
    // std::runtime_error when there's no such row.
    void SetStatus(Transaction& transaction, int64_t id, std::string_view status,
        std::string_view statusDetail = {});

    // Makes an active domain its site's primary, clearing the old one in the same
    // transaction. Throws std::runtime_error when the domain isn't there or isn't
    // active, and then changes nothing.
    void SetPrimary(Transaction& transaction, int64_t id);

    // Deletes a domain. Throws std::runtime_error when it's the site's primary:
    // make another the primary first. A domain that isn't there is no error.
    void Delete(Transaction& transaction, int64_t id);

    // Deletes every domain, the primary too, of a site whose setup never finished.
    // Any other site's are left alone.
    void DeleteForProvisioningTenant(Transaction& transaction, int64_t tenantId);

private:
    std::optional<TenantDomainRow> LookupById(Transaction& transaction, int64_t id) const;

    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
