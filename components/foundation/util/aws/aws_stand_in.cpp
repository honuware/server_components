#include "aws_stand_in.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "util/json_util.h"

namespace Aws {
namespace {

using Json::JsonArray;
using Json::JsonObject;
using Json::TextMember;

constexpr size_t kCallsKept = 2000;

AwsError Refusal(int status, const std::string& code, const std::string& message) {
    AwsError::Kind kind = AwsError::Kind::Refused;
    if (status == 429 || status >= 500 || code == "Throttling") {
        kind = AwsError::Kind::Unavailable;
    } else if (status == 412) {
        kind = AwsError::Kind::Stale;
    } else if (status == 404) {
        kind = AwsError::Kind::NotFound;
    } else if (code == "EntityAlreadyExists" || code == "HostedZoneAlreadyExists") {
        kind = AwsError::Kind::AlreadyExists;
    }
    return AwsError(kind, status, code, message);
}

JsonArray& List(Json::Value& state, std::string_view key) {
    Json::Value& list = state[key];
    if (!list.Is<JsonArray>()) {
        list = JsonArray{};
    }
    return list.Get<JsonArray>();
}

std::string NextId(Json::Value& state, const std::string& prefix) {
    const int64_t number = Json::IntMember(state, "next_id", 1);
    state["next_id"] = number + 1;
    return prefix + std::to_string(number);
}

Json::Value Control(const Json::Value& state, std::string_view name) {
    const Json::Value* controls = nullptr;
    const Json::Value* found = nullptr;
    if (state.HasChild("controls", &controls) && controls->HasChild(name, &found)) {
        return *found;
    }
    return Json::Value(nullptr);
}

bool Flag(const Json::Value& state, std::string_view name) {
    const bool* flag = nullptr;
    const Json::Value value = Control(state, name);
    flag = value.TryGet<bool>();
    return flag ? *flag : true;
}

bool DnsIsReady(const Json::Value& state, const std::string& domain) {
    const Json::Value ready = Control(state, "dns_ready");
    if (const JsonArray* domains = ready.TryGet<JsonArray>()) {
        return std::any_of(domains->begin(), domains->end(), [&](const Json::Value& item) {
            const std::string* text = item.TryGet<std::string>();
            return text && *text == domain;
        });
    }
    return Flag(state, "dns_ready");
}

Json::Value JsonFromTenant(const DistributionTenant& tenant) {
    JsonArray domains;
    for (const TenantDomain& domain : tenant.domains) {
        domains.push_back(JsonObject{{"domain", domain.domain}, {"serve_on", domain.serveOn},
            {"status", domain.status}});
    }
    JsonArray parameters;
    for (const auto& [name, value] : tenant.parameters) {
        parameters.push_back(JsonObject{{"name", name}, {"value", value}});
    }
    return JsonObject{{"id", tenant.id}, {"name", tenant.name},
        {"distribution_id", tenant.distributionId},
        {"connection_group_id", tenant.connectionGroupId}, {"etag", tenant.etag},
        {"enabled", tenant.enabled}, {"domains", domains},
        {"certificate_arn", tenant.certificateArn}, {"web_acl_action", tenant.webAclAction},
        {"web_acl_arn", tenant.webAclArn}, {"geo_type", tenant.geoRestrictionType},
        {"geo_locations", Json::JsonFromStringArray(tenant.geoLocations)},
        {"parameters", parameters}};
}

DistributionTenant TenantFromJson(const Json::Value& state, const Json::Value& value) {
    DistributionTenant tenant;
    tenant.id = TextMember(value, "id");
    tenant.name = TextMember(value, "name");
    tenant.distributionId = TextMember(value, "distribution_id");
    tenant.connectionGroupId = TextMember(value, "connection_group_id");
    tenant.etag = TextMember(value, "etag");
    tenant.status = Flag(state, "deployed") ? "Deployed" : "InProgress";
    tenant.enabled = Json::BoolMember(value, "enabled", true);
    for (const Json::Value& item : Json::ArrayMember(value, "domains")) {
        tenant.domains.push_back({TextMember(item, "domain"), TextMember(item, "serve_on"),
            TextMember(item, "status")});
    }
    tenant.certificateArn = TextMember(value, "certificate_arn");
    tenant.webAclAction = TextMember(value, "web_acl_action");
    tenant.webAclArn = TextMember(value, "web_acl_arn");
    tenant.geoRestrictionType = TextMember(value, "geo_type");
    tenant.geoLocations = Json::TextArrayMember(value, "geo_locations");
    for (const Json::Value& item : Json::ArrayMember(value, "parameters")) {
        tenant.parameters.emplace_back(TextMember(item, "name"), TextMember(item, "value"));
    }
    return tenant;
}

Json::Value* FindIn(JsonArray& list, std::string_view key, const std::string& wanted) {
    for (Json::Value& item : list) {
        if (TextMember(item, key) == wanted) {
            return &item;
        }
    }
    return nullptr;
}

Json::Value* FindTenant(Json::Value& state, const std::string& identifier) {
    JsonArray& tenants = List(state, "distribution_tenants");
    Json::Value* found = FindIn(tenants, "id", identifier);
    return found ? found : FindIn(tenants, "name", identifier);
}

Json::Value& TenantOrThrow(Json::Value& state, const std::string& identifier) {
    Json::Value* found = FindTenant(state, identifier);
    if (!found) {
        throw Refusal(404, "EntityNotFound", "The entity was not found.");
    }
    return *found;
}

// A domain is on one distribution tenant at most.
void CheckDomainsAreFree(Json::Value& state, const DistributionTenant& tenant) {
    for (const Json::Value& other : List(state, "distribution_tenants")) {
        if (TextMember(other, "id") == tenant.id) continue;
        const DistributionTenant holder = TenantFromJson(state, other);
        for (const TenantDomain& domain : tenant.domains) {
            if (holder.HasDomain(domain.domain)) {
                throw Refusal(409, "CNAMEAlreadyExists",
                    "The CNAME specified is already defined for CloudFront.");
            }
        }
    }
}

// Its tokens name every domain of the tenant that needs one: all but the first,
// which the distribution's wildcard certificate covers.
JsonArray TokensFor(const DistributionTenant& tenant) {
    JsonArray tokens;
    for (size_t i = 1; i < tenant.domains.size(); ++i) {
        const std::string path = "/.well-known/pki-validation/stand-in-" + std::to_string(i) +
            ".txt";
        tokens.push_back(JsonObject{{"domain", tenant.domains[i].domain},
            {"redirect_from", tenant.domains[i].domain + path},
            {"redirect_to", "validation.example" + path}});
    }
    return tokens;
}

Json::Value& ZoneOrThrow(Json::Value& state, const std::string& id) {
    Json::Value* found = FindIn(List(state, "hosted_zones"), "id", id);
    if (!found) {
        throw Refusal(404, "NoSuchHostedZone", "No hosted zone found with ID: " + id);
    }
    return *found;
}

HostedZone ZoneFromJson(const Json::Value& value) {
    return {TextMember(value, "id"), TextMember(value, "name"),
        TextMember(value, "caller_reference"), Json::TextArrayMember(value, "name_servers")};
}

bool IsZonesOwn(const Json::Value& record, const std::string& zoneName) {
    const std::string type = TextMember(record, "type");
    return TextMember(record, "name") == zoneName && (type == "NS" || type == "SOA");
}

void ApplyChange(JsonArray& records, const RecordChange& change) {
    const auto at = std::find_if(records.begin(), records.end(), [&](const Json::Value& item) {
        return TextMember(item, "name") == change.record.name &&
            TextMember(item, "type") == change.record.type;
    });
    if (change.action == RecordChange::Action::Delete) {
        if (at == records.end() || Util::DnsRecordFromJson(*at) != change.record) {
            throw Refusal(400, "InvalidChangeBatch",
                "Tried to delete resource record set " + change.record.name +
                    " but it was not found");
        }
        records.erase(at);
        return;
    }
    const bool isCname = change.record.type == "CNAME";
    for (const Json::Value& item : records) {
        if (TextMember(item, "name") == change.record.name &&
            TextMember(item, "type") != change.record.type &&
            (isCname || TextMember(item, "type") == "CNAME")) {
            throw Refusal(400, "InvalidChangeBatch",
                "RRSet of type CNAME with DNS name " + change.record.name +
                    ". is not permitted beside other records of that name");
        }
    }
    const Json::Value record = Util::JsonFromDnsRecord(change.record);
    if (at == records.end()) {
        records.push_back(record);
    } else {
        *at = record;
    }
}

// The name whose records public DNS answers with for `name`: itself, or the wildcard
// that covers it. A name that has any record, or a name below it, has no wildcard.
std::string NameThatAnswers(const JsonArray& records, const std::string& name) {
    const auto exists = [&](const std::string& wanted) {
        const std::string below = "." + wanted;
        return std::any_of(records.begin(), records.end(), [&](const Json::Value& item) {
            const std::string has = TextMember(item, "name");
            return has == wanted || (has.size() > below.size() &&
                has.compare(has.size() - below.size(), below.size(), below) == 0);
        });
    };
    std::string at = name;
    while (!exists(at)) {
        const size_t dot = at.find('.');
        if (dot == std::string::npos) return name;
        at = at.substr(dot + 1);
        if (exists("*." + at)) return "*." + at;
    }
    return name;
}

}  // namespace

bool StandInRequested(const Util::EnvironmentReader& environment) {
    return environment(kStandInEnvVar).value_or("") == "1";
}

void RefuseStandInInProduction(bool productionMode, const Util::EnvironmentReader& environment) {
    if (productionMode && environment(kStandInEnvVar)) {
        throw std::runtime_error(std::string(kStandInEnvVar) +
            " is set but this is production mode. The stand-in makes nothing in AWS, so its "
            "sites would look set up and wouldn't be; unset it and restart.");
    }
}

StandInAws::StandInAws(std::string filePath)
    : filePath_(std::move(filePath)), memory_(JsonObject{}) {}

Json::Value StandInAws::Load() const {
    if (filePath_.empty()) {
        return memory_;
    }
    std::ifstream file(filePath_, std::ios::binary);
    if (!file) {
        return JsonObject{};  // the first call makes it
    }
    std::ostringstream text;
    text << file.rdbuf();
    const Json::Value state = Json::Value::FromText(text.str());
    if (!state.Is<JsonObject>()) {
        throw std::runtime_error("The AWS stand-in's file isn't a JSON object: " + filePath_);
    }
    return state;
}

void StandInAws::Save(const Json::Value& state) {
    if (filePath_.empty()) {
        memory_ = state;
        return;
    }
    // Whole, or not at all: somebody may be reading it.
    const std::string temporary = filePath_ + ".new";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << state.ToString();
        if (!file) {
            throw std::runtime_error("Couldn't write the AWS stand-in's file: " + filePath_);
        }
    }
    std::filesystem::rename(temporary, filePath_);
}

void StandInAws::Run(std::string_view operation, std::string_view subject, const Work& work) {
    std::lock_guard<std::mutex> lock(mutex_);
    Json::Value state = Load();
    JsonArray& calls = List(state, "calls");
    calls.push_back(std::string(operation) + " " + std::string(subject));
    if (calls.size() > kCallsKept) {
        calls.erase(calls.begin());
    }

    std::optional<AwsError> failure;
    bool afterTheWork = false;
    const Json::Value fails = Control(state, "fail");
    const Json::Value* fail = nullptr;
    if (fails.HasChild(operation, &fail)) {
        const int64_t times = Json::IntMember(*fail, "times", 1);
        if (times > 0) {
            state["controls"]["fail"][operation]["times"] = times - 1;
            failure = Refusal(static_cast<int>(Json::IntMember(*fail, "status", 503)),
                TextMember(*fail, "code", "ServiceUnavailable"),
                TextMember(*fail, "message", "The stand-in was told to fail."));
            afterTheWork = Json::BoolMember(*fail, "after");
        }
    }
    if (failure && !afterTheWork) {
        Save(state);
        throw *failure;
    }
    Json::Value changed = state;
    try {
        work(changed);
    } catch (const AwsError&) {
        Save(state);  // the call was made, and changed nothing
        throw;
    }
    Save(changed);
    if (failure) {
        throw *failure;
    }
}

DistributionTenant StandInAws::CreateDistributionTenant(const DistributionTenant& tenant) {
    DistributionTenant made = tenant;
    Run("CreateDistributionTenant", tenant.name, [&](Json::Value& state) {
        if (FindTenant(state, tenant.name)) {
            throw Refusal(409, "EntityAlreadyExists", "The entity already exists.");
        }
        CheckDomainsAreFree(state, tenant);
        made.id = NextId(state, "dt_");
        made.etag = NextId(state, "E");
        for (TenantDomain& domain : made.domains) {
            domain.status = "active";
        }
        List(state, "distribution_tenants").push_back(JsonFromTenant(made));
        made = TenantFromJson(state, JsonFromTenant(made));
    });
    return made;
}

std::optional<DistributionTenant> StandInAws::GetDistributionTenant(
    const std::string& identifier) {
    std::optional<DistributionTenant> result;
    Run("GetDistributionTenant", identifier, [&](Json::Value& state) {
        if (const Json::Value* found = FindTenant(state, identifier)) {
            result = TenantFromJson(state, *found);
        }
    });
    return result;
}

DistributionTenant StandInAws::UpdateDistributionTenant(const DistributionTenant& tenant,
    const std::optional<ManagedCertificateRequest>& request) {
    DistributionTenant updated = tenant;
    Run("UpdateDistributionTenant", tenant.name, [&](Json::Value& state) {
        Json::Value& stored = TenantOrThrow(state, tenant.id);
        const DistributionTenant before = TenantFromJson(state, stored);
        if (before.etag != tenant.etag) {
            throw Refusal(412, "PreconditionFailed",
                "The precondition in one or more of the request fields evaluated to false.");
        }
        CheckDomainsAreFree(state, tenant);
        Json::Value* certificate =
            FindIn(List(state, "certificates"), "tenant_id", tenant.id);
        if (request) {
            if (certificate && TextMember(*certificate, "status") == kCertificatePending) {
                throw Refusal(400, "InvalidArgument",
                    "The distribution tenant has a pending certificate request.");
            }
            const Json::Value asked = JsonObject{{"tenant_id", tenant.id},
                {"arn", NextId(state, "arn:aws:acm:us-east-1:000000000000:certificate/stand-in-")},
                {"status", std::string(kCertificatePending)},
                {"token_host", request->validationTokenHost}, {"tokens", TokensFor(tenant)}};
            if (certificate) {
                *certificate = asked;
            } else {
                List(state, "certificates").push_back(asked);
            }
        }
        const bool attaches = tenant.certificateArn != before.certificateArn;
        if (attaches && !tenant.certificateArn.empty() &&
            (!certificate || TextMember(*certificate, "arn") != tenant.certificateArn ||
                TextMember(*certificate, "status") != kCertificateIssued)) {
            throw Refusal(400, "InvalidArgument", "The certificate can't be used.");
        }
        for (TenantDomain& domain : updated.domains) {
            const bool isNew = !before.HasDomain(domain.domain);
            if (isNew && !request && !DnsIsReady(state, domain.domain)) {
                throw Refusal(400, "InvalidArgument",
                    "No certificate covers " + domain.domain + ", and its DNS doesn't point here.");
            }
            if (isNew) {
                domain.status = "inactive";
            }
            if (attaches) {
                domain.status = "active";
            }
        }
        updated.etag = NextId(state, "E");
        TenantOrThrow(state, tenant.id) = JsonFromTenant(updated);
        updated = TenantFromJson(state, JsonFromTenant(updated));
    });
    return updated;
}

ConnectionGroup StandInAws::GetConnectionGroup(const std::string& identifier) {
    Run("GetConnectionGroup", identifier, [](Json::Value&) {});
    return {identifier, "d111111abcdef8.cloudfront.net"};
}

std::optional<ManagedCertificate> StandInAws::GetManagedCertificateDetails(
    const std::string& tenantIdentifier) {
    std::optional<ManagedCertificate> result;
    Run("GetManagedCertificateDetails", tenantIdentifier, [&](Json::Value& state) {
        const std::string tenantId = TextMember(TenantOrThrow(state, tenantIdentifier), "id");
        Json::Value* found = FindIn(List(state, "certificates"), "tenant_id", tenantId);
        if (!found) {
            return;
        }
        if (TextMember(*found, "status") == kCertificatePending) {
            const Json::Value status = Control(state, "certificate");
            const std::string* text = status.TryGet<std::string>();
            (*found)["status"] = text ? *text : std::string(kCertificateIssued);
        }
        result.emplace();
        result->arn = TextMember(*found, "arn");
        result->status = TextMember(*found, "status");
        for (const Json::Value& token : Json::ArrayMember(*found, "tokens")) {
            result->tokens.push_back({TextMember(token, "domain"),
                TextMember(token, "redirect_from"), TextMember(token, "redirect_to")});
        }
    });
    return result;
}

DomainDnsStatus StandInAws::VerifyDnsConfiguration(
    const std::string& tenantIdentifier, const std::string& domain) {
    DomainDnsStatus result{domain, "invalid-configuration", "The stand-in was told it isn't ready"};
    Run("VerifyDnsConfiguration", domain, [&](Json::Value& state) {
        TenantOrThrow(state, tenantIdentifier);
        if (DnsIsReady(state, domain)) {
            result = {domain, "valid-configuration", ""};
        }
    });
    return result;
}

HostedZone StandInAws::CreateHostedZone(const std::string& domain,
    const std::string& callerReference, const std::string& comment) {
    HostedZone zone{"", domain, callerReference, {}};
    Run("CreateHostedZone", domain, [&](Json::Value& state) {
        if (FindIn(List(state, "hosted_zones"), "caller_reference", callerReference)) {
            throw Refusal(409, "HostedZoneAlreadyExists",
                "A hosted zone has already been created with the specified caller reference.");
        }
        zone.id = NextId(state, "Z");
        zone.nameServers = {"ns-1." + zone.id + ".example", "ns-2." + zone.id + ".example",
            "ns-3." + zone.id + ".example", "ns-4." + zone.id + ".example"};
        Util::DnsRecordSet servers{domain, "NS", 172800, zone.nameServers, "", ""};
        List(state, "hosted_zones").push_back(JsonObject{{"id", zone.id}, {"name", domain},
            {"caller_reference", callerReference}, {"comment", comment},
            {"name_servers", Json::JsonFromStringArray(zone.nameServers)},
            {"records", JsonArray{Util::JsonFromDnsRecord(servers)}}});
    });
    return zone;
}

std::optional<HostedZone> StandInAws::FindHostedZone(const std::string& domain) {
    std::optional<HostedZone> zone;
    Run("FindHostedZone", domain, [&](Json::Value& state) {
        if (const Json::Value* found = FindIn(List(state, "hosted_zones"), "name", domain)) {
            zone = ZoneFromJson(*found);
            zone->nameServers.clear();
        }
    });
    return zone;
}

HostedZone StandInAws::GetHostedZone(const std::string& id) {
    HostedZone zone;
    Run("GetHostedZone", id,
        [&](Json::Value& state) { zone = ZoneFromJson(ZoneOrThrow(state, id)); });
    return zone;
}

void StandInAws::DeleteHostedZone(const std::string& id) {
    Run("DeleteHostedZone", id, [&](Json::Value& state) {
        const Json::Value zone = ZoneOrThrow(state, id);
        for (const Json::Value& record : Json::ArrayMember(zone, "records")) {
            if (!IsZonesOwn(record, TextMember(zone, "name"))) {
                throw Refusal(400, "HostedZoneNotEmpty",
                    "The hosted zone contains resource records that are not SOA or NS records.");
            }
        }
        JsonArray& zones = List(state, "hosted_zones");
        zones.erase(std::find_if(zones.begin(), zones.end(),
            [&](const Json::Value& item) { return TextMember(item, "id") == id; }));
    });
}

std::vector<Util::DnsRecordSet> StandInAws::ListRecords(const std::string& zoneId) {
    std::vector<Util::DnsRecordSet> records;
    Run("ListRecords", zoneId, [&](Json::Value& state) {
        for (const Json::Value& item :
             Json::ArrayMember(ZoneOrThrow(state, zoneId), "records")) {
            records.push_back(Util::DnsRecordFromJson(item));
        }
    });
    return records;
}

std::string StandInAws::ChangeRecords(const std::string& zoneId,
    const std::vector<RecordChange>& changes, const std::string&) {
    std::string changeId;
    Run("ChangeRecords", zoneId, [&](Json::Value& state) {
        JsonArray& records = List(ZoneOrThrow(state, zoneId), "records");
        for (const RecordChange& change : changes) {
            ApplyChange(records, change);
        }
        changeId = NextId(state, "C");
    });
    return changeId;
}

bool StandInAws::IsChangeLive(const std::string& changeId) {
    bool live = false;
    Run("IsChangeLive", changeId,
        [&](Json::Value& state) { live = Flag(state, "change_live"); });
    return live;
}

std::optional<Util::DnsRecordSet> StandInAws::Lookup(
    std::string_view name, std::string_view type) {
    std::optional<Util::DnsRecordSet> result;
    Run("Lookup", std::string(name) + " " + std::string(type), [&](Json::Value& state) {
        const Json::Value records = Control(state, "public_dns");
        if (const JsonArray* list = records.TryGet<JsonArray>()) {
            const std::string answers = NameThatAnswers(*list, std::string(name));
            for (const Json::Value& item : *list) {
                if (TextMember(item, "name") == answers && TextMember(item, "type") == type) {
                    result = Util::DnsRecordFromJson(item);
                    result->name = std::string(name);
                }
            }
        }
    });
    return result;
}

bool StandInAws::SiteIsHealthy(const std::string& domain) {
    bool healthy = false;
    Run("SiteIsHealthy", domain,
        [&](Json::Value& state) { healthy = Flag(state, "site_healthy"); });
    return healthy;
}

void StandInAws::SetControl(std::string_view name, const Json::Value& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    Json::Value state = Load();
    state["controls"][name] = value;
    Save(state);
}

void StandInAws::FailNext(std::string_view operation, int status, std::string_view code,
    std::string_view message, int times, bool afterTheWork) {
    SetControl("fail", JsonObject{{std::string(operation),
        JsonObject{{"status", status}, {"code", std::string(code)},
            {"message", std::string(message)}, {"times", times}, {"after", afterTheWork}}}});
}

std::vector<std::string> StandInAws::Calls() {
    std::lock_guard<std::mutex> lock(mutex_);
    return Json::TextArrayMember(Load(), "calls");
}

int StandInAws::CountCalls(std::string_view operation) {
    const std::string start = std::string(operation) + " ";
    int count = 0;
    for (const std::string& call : Calls()) {
        count += call.rfind(start, 0) == 0 ? 1 : 0;
    }
    return count;
}

}  // namespace Aws
