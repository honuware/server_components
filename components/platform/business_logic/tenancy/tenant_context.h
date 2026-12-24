#pragma once

#include <cstdint>
#include <string>

#include "db_schema/tenants.h"

namespace Tenancy {

// The resolved identity of a tenant for one request. An immutable value type,
// produced by a TenantResolver (from the control DB or a fixed configuration) and
// carried through the request edge into the per-tenant resource registry.
struct TenantContext {
    int64_t tenantId = 0;
    std::string siteKey;
    std::string databaseName;
    std::string displayName;
    // 'active' / 'suspended' / 'provisioning'. Only an active site is served
    // (IsServed). Lets the request edge distinguish an unknown site
    // (Resolve → empty) from a suspended one (Resolve → context with this set).
    std::string status;
    // Per-tenant connection-pool bound, carried here so the Phase 2 provider
    // factory needs no second control-DB lookup.
    int64_t maxConnections = 1;
};

// Whether a site may answer requests. Any status but 'active' says no, one this
// code doesn't know included. An empty one is a context made by hand, for a
// deployment with one site: the `tenants` column is never empty.
inline bool IsServed(const TenantContext& context) {
    return context.status.empty() || context.status == DbSchema::kTenantStatusActive;
}

}  // namespace Tenancy
