#include "request_site.h"

#include <optional>

#include "web_app.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/tenants.h"
#include "util/domain_name.h"

namespace Endpoints {

RequestSite FindRequestSite(
    Tenancy::TenantResolver* resolver,
    Tenancy::TenancyMode mode,
    Tenancy::TenantResourceRegistry* registry,
    const crow::request& req) {
    using Outcome = RequestSite::Outcome;
    RequestSite site;
    if (resolver == nullptr) {
        return site;
    }
    const bool control = mode == Tenancy::TenancyMode::Control;
    site.siteKey = req.get_header_value(std::string(Tenancy::kSiteHeaderName));
    if (control && site.siteKey.empty()) {
        site.outcome = Outcome::MissingHeader;
        return site;
    }

    std::optional<Tenancy::TenantContext> found;
    try {
        if (control && site.siteKey == Tenancy::kSiteFromHost) {
            site.byHost = true;
            if (const auto domain = Util::DomainFromHostHeader(req.get_header_value("Host"))) {
                site.domain = *domain;
                if (auto hostTenant = resolver->ResolveHost(*domain)) {
                    found = std::move(hostTenant->context);
                    site.primaryDomain = std::move(hostTenant->primaryDomain);
                }
            }
        } else {
            found = resolver->Resolve(site.siteKey);
        }
    } catch (const std::exception&) {
        // The resolver has logged it.
        site.outcome = Outcome::Unavailable;
        return site;
    }

    if (!found) {
        site.outcome = Outcome::Unknown;
    } else if (!Tenancy::IsServed(*found)) {
        // A setup that isn't finished is nobody's site yet, so it's unknown.
        site.outcome = found->status == DbSchema::kTenantStatusSuspended
            ? Outcome::Suspended : Outcome::Unknown;
        if (registry != nullptr) {
            registry->Evict(found->tenantId);
        }
    } else {
        site.outcome = Outcome::Found;
        site.tenant = std::move(*found);
    }
    return site;
}

RequestSite RequestSiteFor(WebApp& webApp, const crow::request& req) {
    if (req.middleware_context != nullptr) {
        const TenantResolutionGuard::context& guarded =
            webApp.GetApp().get_context<TenantResolutionGuard>(req);
        if (guarded.resolved) {
            return guarded.site;
        }
    }
    return FindRequestSite(webApp.GetTenantResolver().get(), webApp.GetTenancyMode(),
        webApp.GetTenantResourceRegistry().get(), req);
}

}  // namespace Endpoints
