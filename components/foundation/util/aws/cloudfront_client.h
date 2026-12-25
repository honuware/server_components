#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util/aws/aws_api.h"

namespace Aws {

// One domain of a distribution tenant.
struct TenantDomain {
    std::string domain;
    std::string serveOn;  // empty unless the tenant uses address-based selection
    std::string status;   // "active" or "inactive"; read only

    bool operator==(const TenantDomain&) const = default;
};

// One client site in CloudFront: its own domains and certificate, on the origins
// and behaviours of a shared multi-tenant distribution.
//
// An update replaces everything, so whatever a person set by hand is read here and
// sent back as it was.
struct DistributionTenant {
    std::string id;
    std::string name;
    std::string distributionId;
    std::string connectionGroupId;
    std::string etag;    // the version read: an update of any other is refused
    std::string status;  // "Deployed" once every edge has it
    bool enabled = true;
    std::vector<TenantDomain> domains;
    // The tenant's own certificate, beside the distribution's.
    std::string certificateArn;
    std::string webAclAction;
    std::string webAclArn;
    std::string geoRestrictionType;
    std::vector<std::string> geoLocations;
    std::vector<std::pair<std::string, std::string>> parameters;

    bool IsDeployed() const { return status == "Deployed"; }
    bool HasDomain(std::string_view domain) const;

    bool operator==(const DistributionTenant&) const = default;
};

struct ConnectionGroup {
    std::string id;
    // Where clients' DNS points: "d111111abcdef8.cloudfront.net".
    std::string routingEndpoint;
};

// Who shows the certificate authority the proof that a domain is ours.
inline constexpr std::string_view kTokenHostCloudFront = "cloudfront";
inline constexpr std::string_view kTokenHostSelf = "self-hosted";

struct ManagedCertificateRequest {
    std::string validationTokenHost = std::string(kTokenHostCloudFront);
    std::string primaryDomainName;
};

inline constexpr std::string_view kCertificatePending = "pending-validation";
inline constexpr std::string_view kCertificateIssued = "issued";

// What proves one domain is ours while its website is still somewhere else: a file
// at redirectFrom, or a redirect from there to redirectTo.
struct ValidationToken {
    std::string domain;
    std::string redirectFrom;
    std::string redirectTo;

    bool operator==(const ValidationToken&) const = default;
};

struct ManagedCertificate {
    std::string arn;
    std::string status;
    std::vector<ValidationToken> tokens;
};

struct DomainDnsStatus {
    std::string domain;
    std::string status;
    std::string reason;

    bool PointsHere() const { return status == "valid-configuration"; }
};

// The part of CloudFront a client site needs. Every method throws AwsError.
class CloudFrontClient {
public:
    virtual ~CloudFrontClient() = default;

    // Uses name, distributionId, connectionGroupId, enabled and domains.
    virtual DistributionTenant CreateDistributionTenant(const DistributionTenant& tenant) = 0;

    // By id, ARN or name. std::nullopt when there's none.
    virtual std::optional<DistributionTenant> GetDistributionTenant(
        const std::string& identifier) = 0;

    // Replaces the tenant with `tenant`, as read and then changed. Refused as Stale
    // when it isn't the latest version. `request` also asks for a certificate that
    // covers the domains; CloudFront allows one pending request per tenant.
    virtual DistributionTenant UpdateDistributionTenant(const DistributionTenant& tenant,
        const std::optional<ManagedCertificateRequest>& request = std::nullopt) = 0;

    virtual ConnectionGroup GetConnectionGroup(const std::string& identifier) = 0;

    // The certificate the tenant asked for last. std::nullopt when it never did.
    virtual std::optional<ManagedCertificate> GetManagedCertificateDetails(
        const std::string& tenantIdentifier) = 0;

    // Whether `domain` points at the tenant's connection group.
    virtual DomainDnsStatus VerifyDnsConfiguration(
        const std::string& tenantIdentifier, const std::string& domain) = 0;
};

using CloudFrontClientPtr = std::shared_ptr<CloudFrontClient>;

CloudFrontClientPtr MakeCloudFrontClient(Http::HttpClientPtr http,
    std::shared_ptr<CredentialChain> credentials, AwsApi::Hooks hooks = {});

}  // namespace Aws
