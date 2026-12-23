#include "platform_site.h"

#include <optional>

#include "db_schema/tenants.h"

namespace Tenancy {

std::string ReadPlatformSiteKey(const Util::EnvironmentReader& environment) {
    return environment(kPlatformSiteKeyEnvVar).value_or("");
}

bool IsPlatformSite(std::string_view platformSiteKey, std::string_view siteKey) {
    return platformSiteKey.empty() || platformSiteKey == siteKey;
}

TenantResourcesPtr FindPlatformSite(
    std::string_view platformSiteKey, TenantResolver* resolver, TenantResourceRegistry* registry) {
    // An empty key would resolve to whichever site a fixed deployment serves.
    if (platformSiteKey.empty() || resolver == nullptr || registry == nullptr) {
        return nullptr;
    }
    const std::optional<TenantContext> site = resolver->Resolve(platformSiteKey);
    if (!site || site->status == DbSchema::kTenantStatusSuspended) {
        return nullptr;
    }
    TenantResourcesPtr resources = registry->GetOrCreate(*site);
    if (!resources || !resources->transactionProvider || !resources->databaseHelper) {
        return nullptr;
    }
    return resources;
}

}  // namespace Tenancy
