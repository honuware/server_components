#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "util/aws/cloudfront_client.h"
#include "util/aws/route53_client.h"
#include "util/env.h"
#include "util/json_value.h"
#include "util/public_dns.h"

namespace Aws {

// "1" makes the site worker use the stand-in below instead of AWS.
inline constexpr const char* kStandInEnvVar = "HONUWARE_AWS_STAND_IN";
// Where the stand-in keeps its state; in memory when it's unset.
inline constexpr const char* kStandInFileEnvVar = "HONUWARE_AWS_STAND_IN_FILE";

bool StandInRequested(const Util::EnvironmentReader& environment);

// Throws std::runtime_error naming the variable when a production server or worker
// is started with the stand-in on: its sites would look set up, and wouldn't be.
void RefuseStandInInProduction(bool productionMode, const Util::EnvironmentReader& environment);

// CloudFront, Route 53 and public DNS made up, for tests and walkthroughs: nothing
// leaves the machine. It refuses what AWS refuses (a name or domain used twice, an
// old version, a second pending certificate).
//
// Its state is one JSON object, in memory or in a file that's read again at every
// call, so a person or a script can change it while a worker runs. "controls" says
// how it behaves:
//   "dns_ready"     whether domains point at CloudFront: true (the default), false,
//                   or a list of the ones that do
//   "deployed"      whether a distribution tenant is deployed (default true)
//   "change_live"   whether a change to a zone is everywhere (default true)
//   "certificate"   the status of a certificate asked for (default "issued")
//   "site_healthy"  what a new site's health check finds (default true)
//   "public_dns"    what a domain has in public now: [{"name", "type", "values"}].
//                   A "*." name answers for the names under it that have nothing
//   "fail"          {"<operation>": {"code", "message", "status", "times",
//                   "after"}}: that many calls fail (default 1). With "after", the
//                   call does its work first and only its answer is lost.
// "calls" lists what was asked for, as "<operation> <subject>".
class StandInAws : public CloudFrontClient, public Route53Client, public Util::PublicDns {
public:
    explicit StandInAws(std::string filePath = {});

    DistributionTenant CreateDistributionTenant(const DistributionTenant& tenant) override;
    std::optional<DistributionTenant> GetDistributionTenant(
        const std::string& identifier) override;
    DistributionTenant UpdateDistributionTenant(const DistributionTenant& tenant,
        const std::optional<ManagedCertificateRequest>& request) override;
    ConnectionGroup GetConnectionGroup(const std::string& identifier) override;
    std::optional<ManagedCertificate> GetManagedCertificateDetails(
        const std::string& tenantIdentifier) override;
    DomainDnsStatus VerifyDnsConfiguration(
        const std::string& tenantIdentifier, const std::string& domain) override;

    HostedZone CreateHostedZone(const std::string& domain, const std::string& callerReference,
        const std::string& comment) override;
    std::optional<HostedZone> FindHostedZone(const std::string& domain) override;
    HostedZone GetHostedZone(const std::string& id) override;
    void DeleteHostedZone(const std::string& id) override;
    std::vector<Util::DnsRecordSet> ListRecords(const std::string& zoneId) override;
    std::string ChangeRecords(const std::string& zoneId,
        const std::vector<RecordChange>& changes, const std::string& comment) override;
    bool IsChangeLive(const std::string& changeId) override;

    std::optional<Util::DnsRecordSet> Lookup(
        std::string_view name, std::string_view type) override;

    // What the health check of a site at `domain` finds.
    bool SiteIsHealthy(const std::string& domain);

    void SetControl(std::string_view name, const Json::Value& value);
    // Makes the next `times` calls of one operation fail.
    void FailNext(std::string_view operation, int status, std::string_view code,
        std::string_view message, int times = 1, bool afterTheWork = false);
    std::vector<std::string> Calls();
    // How many times an operation was asked for, on any subject.
    int CountCalls(std::string_view operation);

private:
    using Work = std::function<void(Json::Value& state)>;

    // Reads the state, notes the call, runs `work` on it and saves it, failing as
    // "controls" says.
    void Run(std::string_view operation, std::string_view subject, const Work& work);
    Json::Value Load() const;
    void Save(const Json::Value& state);

    std::mutex mutex_;
    std::string filePath_;
    Json::Value memory_;
};

using StandInAwsPtr = std::shared_ptr<StandInAws>;

}  // namespace Aws
