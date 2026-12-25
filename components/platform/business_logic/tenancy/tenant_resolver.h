#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "tenant_context.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/env.h"
#include "util/log_throttle.h"

namespace Tenancy {

// Thrown when a site can't be looked up right now, which isn't the same as there
// being no such site: the edge answers 503, not 421.
class TenantLookupUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The site an address belongs to, and that site's primary address (empty when it
// has none that is active).
struct HostTenant {
    TenantContext context;
    std::string primaryDomain;
};

// Resolves a CloudFront site key (the X-Honuware-Site header value) to a
// TenantContext. No request-path coupling here — Phase 3 wires the chosen
// implementation into the endpoint edge.
class TenantResolver {
public:
    virtual ~TenantResolver() = default;

    // Resolves a site key. Empty when the site is unknown. A site that isn't
    // served resolves WITH its status, so the edge can tell suspended from
    // unknown: check Tenancy::IsServed before using it.
    virtual std::optional<TenantContext> Resolve(std::string_view siteKey) = 0;

    // Resolves the address a visitor used, written as Util::DomainFromHostHeader
    // gives it. Empty when no site has it as an active domain, and always from a
    // resolver that doesn't know addresses.
    virtual std::optional<HostTenant> ResolveHost(std::string_view /*domain*/) {
        return std::nullopt;
    }

    // Every active site this server can be asked for, read afresh. std::nullopt
    // from a resolver that can't tell, which isn't the same as none.
    virtual std::optional<std::vector<TenantContext>> ListActive() { return std::nullopt; }

    // Drops cached entries (call after onboarding / a status change). A no-op for
    // resolvers without a cache.
    virtual void Invalidate(std::string_view siteKey) = 0;
    virtual void InvalidateAll() = 0;
};

// How long a site's record is trusted before it's read again
// (HONUWARE_TENANT_CACHE_SECONDS). A whole number of seconds from 0, which keeps
// nothing, to 3600; anything else, or unset, is 30.
inline constexpr const char* kTenantCacheSecondsEnvVar = "HONUWARE_TENANT_CACHE_SECONDS";
inline constexpr std::chrono::seconds kDefaultTenantCacheTime{30};
std::chrono::seconds ReadTenantCacheTime(
    const Util::EnvironmentReader& environment = Util::ProcessEnvironment());

// Multi-tenant deployments: resolves against the control database's `tenants` and
// `tenant_domains` tables.
//
// An answer is kept for `cacheTime`, so adding, changing or suspending a site
// takes effect on a running server within that time. Only sites that were found
// are kept: an unknown one is looked up each time, except a key or address that
// isn't ASCII, which is never looked up.
//
// When the control database can't be reached, an answer that has run out is used
// for up to kStaleAnswerTime more, and anything else throws
// TenantLookupUnavailable. The database is then asked again at most every
// kRetryAfterFailure, so requests don't queue up behind connections that hang.
class ControlDbTenantResolver : public TenantResolver {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    static constexpr std::chrono::minutes kStaleAnswerTime{10};
    static constexpr std::chrono::seconds kRetryAfterFailure{5};

    ControlDbTenantResolver(
        TransactionProviderPtr controlProvider,
        DatabaseHelper controlDatabaseHelper,
        std::chrono::seconds cacheTime = ReadTenantCacheTime(),
        Clock clock = &std::chrono::steady_clock::now);

    std::optional<TenantContext> Resolve(std::string_view siteKey) override;
    std::optional<HostTenant> ResolveHost(std::string_view domain) override;
    std::optional<std::vector<TenantContext>> ListActive() override;
    // Also drops the addresses that led to the site.
    void Invalidate(std::string_view siteKey) override;
    void InvalidateAll() override;

private:
    template <typename T>
    struct Kept {
        T value;
        std::chrono::steady_clock::time_point readAt;
    };
    template <typename T>
    using Cache = std::unordered_map<std::string, Kept<T>>;

    // An address: the site it leads to, whose own record is kept once, by key.
    struct HostEntry {
        std::string siteKey;
        std::string primaryDomain;
    };

    // The kept answer for `key`, or what `read` finds in the control database.
    template <typename T>
    std::optional<T> Find(Cache<T>& cache, const std::string& key,
        const std::function<std::optional<T>(Transaction&)>& read);

    TransactionProviderPtr controlProvider_;
    DatabaseHelper controlDatabaseHelper_;
    const std::chrono::seconds cacheTime_;
    const Clock clock_;
    Util::LogThrottle outageLog_{std::chrono::minutes(1)};
    std::mutex mutex_;
    Cache<TenantContext> sites_;
    Cache<HostEntry> hosts_;
    // Moved on by Invalidate, so an answer read before it isn't kept after it.
    uint64_t generation_ = 0;
    std::optional<std::chrono::steady_clock::time_point> retryAt_;
};

// Single-tenant consumers + local dev: serves one fixed tenant with NO control
// database. Resolve succeeds for an empty site key (dev / single-tenant, where
// CloudFront injects no header) and for the tenant's own site key; any OTHER site
// key returns empty so the edge can reject a contradicting header. This is the
// zero-ceremony production path for single-tenant honuware consumers.
//
// Its site is the deployment's primary database, so HONUWARE_DB_NAME overrides
// context.databaseName here, as it does for MakeProductionDatabaseHelper. Nothing
// after this applies it again.
class FixedTenantResolver : public TenantResolver {
public:
    explicit FixedTenantResolver(TenantContext context);

    std::optional<TenantContext> Resolve(std::string_view siteKey) override;
    std::optional<std::vector<TenantContext>> ListActive() override;
    void Invalidate(std::string_view siteKey) override;
    void InvalidateAll() override;

private:
    TenantContext context_;
};

}  // namespace Tenancy
