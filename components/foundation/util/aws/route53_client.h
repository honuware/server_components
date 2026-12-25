#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "util/aws/aws_api.h"
#include "util/dns_record.h"

namespace Aws {

// The hosted zone every alias of a CloudFront address names.
// https://docs.aws.amazon.com/Route53/latest/APIReference/API_AliasTarget.html
inline constexpr std::string_view kCloudFrontAliasZone = "Z2FDTNDATAQYW2";

struct HostedZone {
    std::string id;    // "Z1PA6795UKMFR9"
    std::string name;  // no trailing dot
    std::string callerReference;
    // The four a domain's registrar is given. FindHostedZone leaves them empty.
    std::vector<std::string> nameServers;
};

struct RecordChange {
    enum class Action { Upsert, Delete };
    Action action = Action::Upsert;
    Util::DnsRecordSet record;  // to delete one, exactly as it is
};

// The part of Route 53 a client's domain needs. Every method throws AwsError.
class Route53Client {
public:
    virtual ~Route53Client() = default;

    // `callerReference` names this request: the same one never makes two zones, and
    // is refused as AlreadyExists.
    virtual HostedZone CreateHostedZone(const std::string& domain,
        const std::string& callerReference, const std::string& comment) = 0;

    // The public zone for exactly `domain`. std::nullopt when there's none.
    virtual std::optional<HostedZone> FindHostedZone(const std::string& domain) = 0;

    virtual HostedZone GetHostedZone(const std::string& id) = 0;

    // Refused while the zone has any record but its own NS and SOA. No setup job
    // calls it.
    virtual void DeleteHostedZone(const std::string& id) = 0;

    // Every record of the zone, its own NS and SOA too.
    virtual std::vector<Util::DnsRecordSet> ListRecords(const std::string& zoneId) = 0;

    // Makes all the changes or none. Returns the change's id, for IsChangeLive.
    virtual std::string ChangeRecords(const std::string& zoneId,
        const std::vector<RecordChange>& changes, const std::string& comment) = 0;

    // Whether every one of Route 53's servers has the change.
    virtual bool IsChangeLive(const std::string& changeId) = 0;
};

using Route53ClientPtr = std::shared_ptr<Route53Client>;

Route53ClientPtr MakeRoute53Client(Http::HttpClientPtr http,
    std::shared_ptr<CredentialChain> credentials, AwsApi::Hooks hooks = {});

}  // namespace Aws
