#pragma once

#include <string>
#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

// The addresses each site answers at. A request whose site header is `by-host`
// is matched to its site here, by the domain the visitor used. Like `tenants`, it
// lives ONLY in the control database: MakeControlDatabaseInfo assembles it, and
// MakeFrameworkTables never does.
inline constexpr std::string_view kTenantDomainsTable = "tenant_domains";
inline constexpr std::string_view kTenantDomainsId = "id";
inline constexpr std::string_view kTenantDomainsTenantId = "tenant_id";
// As Util::IsDomainName wants it: lower case, no scheme, port, path or trailing dot.
inline constexpr std::string_view kTenantDomainsDomain = "domain";
// The address the site's others redirect to. At most one per site.
inline constexpr std::string_view kTenantDomainsIsPrimary = "is_primary";
inline constexpr std::string_view kTenantDomainsDnsMode = "dns_mode";
inline constexpr std::string_view kTenantDomainsStatus = "status";
// What a person needs to know about the status (what failed, what to do).
inline constexpr std::string_view kTenantDomainsStatusDetail = "status_detail";
inline constexpr std::string_view kTenantDomainsCreatedUs = "created_us";
inline constexpr std::string_view kTenantDomainsUpdatedUs = "updated_us";

// Whose DNS holds the domain: under the platform's own domain, the client's
// provider, or a Route 53 zone of ours.
inline constexpr std::string_view kDnsModePlatform = "platform";
inline constexpr std::string_view kDnsModeExternal = "external";
inline constexpr std::string_view kDnsModeRoute53 = "route53";

// Only an `active` domain finds its site.
inline constexpr std::string_view kDomainStatusPendingDns = "pending_dns";
inline constexpr std::string_view kDomainStatusPendingCertificate = "pending_certificate";
inline constexpr std::string_view kDomainStatusActive = "active";
inline constexpr std::string_view kDomainStatusFailed = "failed";

inline constexpr std::string_view kTenantDomainsDnsModeCheck = "tenant_domains_dns_mode_check";
inline constexpr std::string_view kTenantDomainsStatusCheck = "tenant_domains_status_check";
inline constexpr std::string_view kTenantDomainsOnePrimaryIndex = "tenant_domains_one_primary_idx";

void MakeTenantDomainsTable(DatabaseInfo databaseInfo);

// The partial unique index behind "at most one primary per site". DatabaseInfo
// can't describe one, so whatever creates the table runs this after it. Safe to
// run again.
std::string TenantDomainsOnePrimaryIndexSql();

}  // namespace DbSchema
