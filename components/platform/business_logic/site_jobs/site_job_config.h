#pragma once

#include <functional>
#include <string>

#include "util/aws/cloudfront_client.h"
#include "util/aws/route53_client.h"
#include "util/env.h"
#include "util/http/http_client.h"
#include "util/public_dns.h"

namespace SiteJobs {

inline constexpr const char* kTemplateIdEnvVar = "HONUWARE_CLOUDFRONT_TEMPLATE_ID";
inline constexpr const char* kConnectionGroupIdEnvVar = "HONUWARE_CLOUDFRONT_CONNECTION_GROUP_ID";
inline constexpr const char* kPlatformDomainEnvVar = "HONUWARE_PLATFORM_DOMAIN";
inline constexpr const char* kDnsWaitDaysEnvVar = "HONUWARE_SITE_DNS_WAIT_DAYS";

struct SiteJobConfig {
    std::string templateId;         // the multi-tenant distribution every site is made from
    std::string connectionGroupId;  // where clients' DNS points
    std::string platformDomain;     // a new site's address is "<site key>.<this>"
    int dnsWaitDays = 30;           // how long a job waits for a client's DNS

    // Throws std::runtime_error naming every variable that's missing or wrong. The
    // days are 1 to 365; anything else reads as 30.
    static SiteJobConfig FromEnvironment(const Util::EnvironmentReader& environment);
};

// Everything outside the databases that a job talks to.
struct SiteServices {
    Aws::CloudFrontClientPtr cloudFront;
    Aws::Route53ClientPtr route53;
    Util::PublicDnsPtr publicDns;
    // Asks a site for its own details at its address, which only a server that knows
    // the site and reaches its database can give. Throws std::runtime_error saying
    // what it found when the site isn't well.
    std::function<void(const std::string& domain)> checkHealth;
};

// The real ones, or the stand-in when HONUWARE_AWS_STAND_IN says so. Throws
// std::runtime_error for the stand-in in production mode.
SiteServices MakeSiteServices(const Util::EnvironmentReader& environment,
    Http::HttpClientPtr http, bool productionMode);

}  // namespace SiteJobs
