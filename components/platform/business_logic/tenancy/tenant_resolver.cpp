#include "tenant_resolver.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>

#include "db_schema/tenant_domains.h"
#include "sql_util/database_access/database_helper_init.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "util/logging.h"

namespace Tenancy {
namespace {

TenantContext ContextFromRow(const TableHelpers::TenantRow& row) {
    TenantContext context;
    context.tenantId = row.id;
    context.siteKey = row.siteKey;
    context.databaseName = row.databaseName;
    context.displayName = row.displayName;
    context.status = row.status;
    context.maxConnections = row.maxConnections;
    return context;
}

bool IsAscii(const std::string& text) {
    return std::all_of(text.begin(), text.end(),
        [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

}  // namespace

std::chrono::seconds ReadTenantCacheTime(const Util::EnvironmentReader& environment) {
    const std::string value = environment(kTenantCacheSecondsEnvVar).value_or("");
    const bool isShortNumber = !value.empty() && value.size() <= 4 &&
        std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!isShortNumber || std::stoi(value) > 3600) {
        return kDefaultTenantCacheTime;
    }
    return std::chrono::seconds(std::stoi(value));
}

ControlDbTenantResolver::ControlDbTenantResolver(
    TransactionProviderPtr controlProvider, DatabaseHelper controlDatabaseHelper,
    std::chrono::seconds cacheTime, Clock clock)
    : controlProvider_(std::move(controlProvider)),
      controlDatabaseHelper_(controlDatabaseHelper),
      cacheTime_(cacheTime),
      clock_(std::move(clock)) {}

template <typename T>
std::optional<T> ControlDbTenantResolver::Find(Cache<T>& cache, const std::string& key,
    const std::function<std::optional<T>(Transaction&)>& read) {
    // No site has such a key or address. PostgreSQL refuses one that isn't UTF-8,
    // which would look like an outage below.
    if (!IsAscii(key)) {
        return std::nullopt;
    }
    // From before the read, so an answer is never older than it says.
    const auto now = clock_();
    // A run-out answer, while the control database can't be reached. Call with
    // mutex_ held.
    const auto staleAnswer = [&]() -> std::optional<T> {
        const auto it = cache.find(key);
        if (it == cache.end() || now - it->second.readAt > cacheTime_ + kStaleAnswerTime) {
            return std::nullopt;
        }
        return it->second.value;
    };

    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = cache.find(key);
        if (it != cache.end() && now - it->second.readAt < cacheTime_) {
            return it->second.value;
        }
        if (retryAt_ && now < *retryAt_) {
            if (std::optional<T> stale = staleAnswer()) {
                return stale;
            }
            throw TenantLookupUnavailable("the control database can't be reached");
        }
        generation = generation_;
    }

    std::optional<T> found;
    try {
        controlProvider_->RunInTransaction(
            [&](Transaction& transaction) { found = read(transaction); });
    } catch (const std::exception& e) {
        std::lock_guard<std::mutex> lock(mutex_);
        // From now, not from before the read: a connection can hang for longer.
        retryAt_ = clock_() + kRetryAfterFailure;
        const std::optional<T> stale = staleAnswer();
        int64_t suppressed = 0;
        if (outageLog_.ShouldLog(now, &suppressed)) {
            LogWarning() << "[tenancy] event=control_database_unreachable"
                         << " using=" << (stale ? "last_answer" : "nothing")
                         << " suppressed_since_last=" << suppressed
                         << " error=\"" << e.what() << "\"\n";
        }
        if (stale) {
            return stale;
        }
        throw TenantLookupUnavailable(e.what());
    }

    std::lock_guard<std::mutex> lock(mutex_);
    retryAt_.reset();
    if (generation == generation_) {
        if (found) {
            cache[key] = Kept<T>{*found, now};
        } else {
            cache.erase(key);
        }
    }
    return found;
}

std::optional<TenantContext> ControlDbTenantResolver::Resolve(std::string_view siteKey) {
    const std::string key(siteKey);
    return Find<TenantContext>(sites_, key,
        [&](Transaction& transaction) -> std::optional<TenantContext> {
            const std::optional<TableHelpers::TenantRow> row =
                TableHelpers::Tenants(controlDatabaseHelper_).LookupBySiteKey(transaction, key);
            return row ? std::optional(ContextFromRow(*row)) : std::nullopt;
        });
}

std::optional<HostTenant> ControlDbTenantResolver::ResolveHost(std::string_view domain) {
    const std::string key(domain);
    const std::optional<HostEntry> host = Find<HostEntry>(hosts_, key,
        [&](Transaction& transaction) -> std::optional<HostEntry> {
            const TableHelpers::TenantDomains domains(controlDatabaseHelper_);
            const std::optional<TableHelpers::TenantDomainRow> row =
                domains.LookupByDomain(transaction, key);
            if (!row || row->status != DbSchema::kDomainStatusActive) {
                return std::nullopt;
            }
            const std::optional<TableHelpers::TenantRow> tenant =
                TableHelpers::Tenants(controlDatabaseHelper_).LookupById(transaction, row->tenantId);
            if (!tenant) {
                return std::nullopt;
            }
            const std::optional<TableHelpers::TenantDomainRow> primary =
                domains.ActivePrimary(transaction, row->tenantId);
            return HostEntry{tenant->siteKey, primary ? primary->domain : std::string()};
        });
    if (!host) {
        return std::nullopt;
    }
    // By key, not from the read above, so a site has one record however it's
    // asked for: two of different ages would have the registry rebuild its
    // connections back and forth.
    std::optional<TenantContext> context = Resolve(host->siteKey);
    if (!context) {
        return std::nullopt;
    }
    return HostTenant{std::move(*context), host->primaryDomain};
}

std::optional<std::vector<TenantContext>> ControlDbTenantResolver::ListActive() {
    std::vector<TenantContext> active;
    controlProvider_->RunInTransaction([&](Transaction& transaction) {
        active.clear();
        for (const TableHelpers::TenantRow& row :
             TableHelpers::Tenants(controlDatabaseHelper_).ListActive(transaction)) {
            active.push_back(ContextFromRow(row));
        }
    });
    return active;
}

void ControlDbTenantResolver::Invalidate(std::string_view siteKey) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    sites_.erase(std::string(siteKey));
    for (auto it = hosts_.begin(); it != hosts_.end();) {
        it = it->second.value.siteKey == siteKey ? hosts_.erase(it) : std::next(it);
    }
}

void ControlDbTenantResolver::InvalidateAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    sites_.clear();
    hosts_.clear();
}

FixedTenantResolver::FixedTenantResolver(TenantContext context)
    : context_(std::move(context)) {
    context_.databaseName = PrimaryDatabaseName(context_.databaseName);
}

std::optional<TenantContext> FixedTenantResolver::Resolve(
    std::string_view siteKey) {
    if (siteKey.empty() || siteKey == context_.siteKey) {
        return context_;
    }
    return std::nullopt;
}

std::optional<std::vector<TenantContext>> FixedTenantResolver::ListActive() {
    return std::vector<TenantContext>{context_};
}

void FixedTenantResolver::Invalidate(std::string_view) {}
void FixedTenantResolver::InvalidateAll() {}

}  // namespace Tenancy
