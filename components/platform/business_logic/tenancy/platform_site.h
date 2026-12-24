#pragma once

#include <string>
#include <string_view>

#include "tenant_resolver.h"
#include "tenant_resources.h"
#include "util/env.h"

namespace Tenancy {

// The platform's own site: the one that keeps what every studio asks the people
// who build the platform (Helpdesk Phase 10), and whose admins answer. This
// variable names its site key. Unset, each site is its own: one site alone, a
// developer's machine, a walkthrough.
inline constexpr const char* kPlatformSiteKeyEnvVar = "HONUWARE_PLATFORM_SITE_KEY";

// The variable's value; empty when it's unset.
std::string ReadPlatformSiteKey(
    const Util::EnvironmentReader& environment = Util::ProcessEnvironment());

// Whether the site with this key is the platform's own.
bool IsPlatformSite(std::string_view platformSiteKey, std::string_view siteKey);

// The platform site's resources, its own connections among them, for a request
// that came to another site. nullptr when this deployment doesn't serve that
// site, or has suspended or not finished it: never another site's instead.
//
// Resolving may use the control database, and the platform site's pool may hold a
// single connection: call it, and use what it returns, with no transaction open.
TenantResourcesPtr FindPlatformSite(
    std::string_view platformSiteKey, TenantResolver* resolver, TenantResourceRegistry* registry);

}  // namespace Tenancy
