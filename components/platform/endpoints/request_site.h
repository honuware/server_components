#pragma once

#include <memory>
#include <string>
#include <string_view>

#include <crow/http_request.h>

#include "business_logic/tenancy/tenant_context.h"
#include "business_logic/tenancy/tenant_header.h"

class WebApp;

namespace Tenancy {
    class TenantResolver;
    class TenantResourceRegistry;
}

namespace Endpoints {

// Which site a request is for, or why it's for none.
struct RequestSite {
    enum class Outcome {
        NoTenancy,     // no resolver installed: a server that knows no sites
        Found,         // `tenant` is the site
        MissingHeader, // control mode, and the request names no site
        Unknown,       // no such site or address, or one that isn't ready
        Suspended,
        Unavailable,   // it can't be looked up right now
    };

    Outcome outcome = Outcome::NoTenancy;
    Tenancy::TenantContext tenant;   // only when Found
    // The X-Honuware-Site value, for a log line.
    std::string siteKey;
    // Whether the site was found from the visitor's address, and then the address
    // and the site's primary one (empty when it has none that is active).
    bool byHost = false;
    std::string domain;
    std::string primaryDomain;
};

// Finds a request's site from its headers. THE ONE PLACE that reads them:
// everything that needs a request's site goes through here or RequestSiteFor, so
// nothing can disagree about whose request it is.
//
// In control mode the header `by-host` means the site whose active domain the Host
// header names; any other value is a site key. A site that isn't served has its
// kept resources dropped from `registry` (which may be null).
//
// Never throws, and never answers with a default site: every outcome but Found and
// NoTenancy must be refused.
RequestSite FindRequestSite(
    Tenancy::TenantResolver* resolver,
    Tenancy::TenancyMode mode,
    Tenancy::TenantResourceRegistry* registry,
    const crow::request& req);

// The site TenantResolutionGuard found for this request, so that a site changed
// since then doesn't move a request that is already running. Found afresh where
// the guard hasn't: on the health check, and in a test that calls a route directly.
RequestSite RequestSiteFor(WebApp& webApp, const crow::request& req);

}  // namespace Endpoints
