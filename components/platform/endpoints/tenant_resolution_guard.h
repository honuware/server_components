#pragma once

#include <chrono>
#include <memory>
#include <mutex>

#include <crow/http_request.h>
#include <crow/http_response.h>

#include "business_logic/tenancy/tenant_context.h"
#include "business_logic/tenancy/tenant_header.h"
#include "endpoints/request_site.h"

namespace Tenancy {
    class TenantResolver;
    class TenantResourceRegistry;
}

namespace Endpoints {

// Request-edge tenant resolution (tenancy plan Phase 3.2 / 3.3).
//
// Runs as a Crow middleware so a bad request is rejected uniformly — every
// /api/* route inherits the behavior with zero per-endpoint edits, exactly like
// CloudFrontOriginGuard. On each request it finds the site (FindRequestSite,
// request_site.h), and:
//   - success -> keeps the site in its context and passes through untouched.
//                EndpointAuthHelper takes it from there (RequestSiteFor) and
//                routes the request to that tenant's resources.
//   - failure -> writes a small JSON error and ends the response before any
//                handler runs:
//                  control mode -> 421 Misdirected Request, error one of
//                    "missing_site_header" / "unknown_site" / "site_suspended".
//                    NEVER falls through to a default tenant (that would
//                    cross-serve data).
//                    503 Service Unavailable, error "site_lookup_unavailable",
//                    when the control database can't say which site it is.
//                  fixed mode   -> 400 Bad Request, error "site_mismatch"
//                    (a single-tenant server was sent a header for a different
//                    site; an empty header always resolves in fixed mode).
//
// When no resolver is installed (SetResolver never called) the guard is inert
// and passes every request through — the pre-tenancy single-tenant path and the
// default for any WebApp built without tenancy wiring.
//
// The /api/health prefix is always allow-listed: health probes carry no site
// header and must work in every mode against the deployment's global provider.
class TenantResolutionGuard {
public:
    struct context {
        bool resolved = false;
        Tenancy::TenantContext tenant;
        // How the site was found; its outcome is Found when `resolved`.
        RequestSite site;
    };

    // Wires the resolver + mode. Called (out-of-line) by WebApp::SetTenantResolver
    // so the composition root installs both in one step.
    void SetResolver(
        std::shared_ptr<Tenancy::TenantResolver> resolver,
        Tenancy::TenancyMode mode);

    // The registry a suspended site's resources are dropped from. May be null.
    void SetResourceRegistry(std::shared_ptr<Tenancy::TenantResourceRegistry> registry);

    std::shared_ptr<Tenancy::TenantResolver> GetResolver() const {
        return resolver_;
    }

    void before_handle(crow::request& req, crow::response& res, context& ctx);
    void after_handle(crow::request& req, crow::response& res, context& ctx);

private:
    std::shared_ptr<Tenancy::TenantResolver> resolver_;
    std::shared_ptr<Tenancy::TenantResourceRegistry> registry_;
    Tenancy::TenancyMode mode_ = Tenancy::TenancyMode::Fixed;

    // Rate-limited rejection logging, mirroring CloudFrontOriginGuard so a flood
    // of misdirected requests can't spam the log.
    std::mutex logMutex_;
    std::chrono::steady_clock::time_point lastRejectLog_{};
};

}  // namespace Endpoints
