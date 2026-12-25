#include "route53_client.h"

#include <utility>

#include "util/aws/aws_xml.h"
#include "util/types.h"

namespace Aws {
namespace {

// Each call below names the page it was written from (read 12/25/2026), under
// https://docs.aws.amazon.com/Route53/latest/APIReference/
constexpr const char* kVersion = "/2013-04-01";
constexpr const char* kNamespace = "https://route53.amazonaws.com/doc/2013-04-01/";

// "/hostedzone/Z1PA6795UKMFR9" and "/change/C1PA6795UKMFR9" are named by their
// last part.
std::string WithoutPath(const std::string& id) {
    const size_t slash = id.rfind('/');
    return slash == std::string::npos ? id : id.substr(slash + 1);
}

// Names come with their trailing dot, and "\052" for the star of a wildcard.
std::string ReadName(std::string name) {
    if (name.rfind("\\052", 0) == 0) {
        name.replace(0, 4, "*");
    }
    if (!name.empty() && name.back() == '.') {
        name.pop_back();
    }
    return name;
}

HostedZone ReadZone(const pugi::xml_node& root) {
    const pugi::xml_node item = root.child("HostedZone");
    HostedZone zone;
    zone.id = WithoutPath(item.child_value("Id"));
    zone.name = ReadName(item.child_value("Name"));
    zone.callerReference = item.child_value("CallerReference");
    for (const pugi::xml_node& server :
         root.child("DelegationSet").child("NameServers").children("NameServer")) {
        zone.nameServers.push_back(server.child_value());
    }
    return zone;
}

Util::DnsRecordSet ReadRecord(const pugi::xml_node& item) {
    Util::DnsRecordSet record;
    record.name = ReadName(item.child_value("Name"));
    record.type = item.child_value("Type");
    record.ttlSeconds = item.child("TTL").text().as_llong(record.ttlSeconds);
    for (const pugi::xml_node& value :
         item.child("ResourceRecords").children("ResourceRecord")) {
        record.values.push_back(value.child_value("Value"));
    }
    record.aliasDnsName = ReadName(item.child("AliasTarget").child_value("DNSName"));
    record.aliasHostedZoneId = item.child("AliasTarget").child_value("HostedZoneId");
    return record;
}

void AddRecord(pugi::xml_node change, const Util::DnsRecordSet& record) {
    pugi::xml_node item = change.append_child("ResourceRecordSet");
    Xml::AddText(item, "Name", record.name);
    Xml::AddText(item, "Type", record.type);
    if (!record.aliasDnsName.empty()) {
        pugi::xml_node alias = item.append_child("AliasTarget");
        Xml::AddText(alias, "HostedZoneId", record.aliasHostedZoneId);
        Xml::AddText(alias, "DNSName", record.aliasDnsName);
        Xml::AddText(alias, "EvaluateTargetHealth", "false");
        return;
    }
    Xml::AddText(item, "TTL", std::to_string(record.ttlSeconds));
    pugi::xml_node values = item.append_child("ResourceRecords");
    for (const std::string& value : record.values) {
        Xml::AddText(values.append_child("ResourceRecord"), "Value", value);
    }
}

std::string ZonePath(const std::string& id) {
    return std::string(kVersion) + "/hostedzone/" + WithoutPath(id);
}

class HttpRoute53Client : public Route53Client {
public:
    HttpRoute53Client(Http::HttpClientPtr http, std::shared_ptr<CredentialChain> credentials,
        AwsApi::Hooks hooks)
        : api_({"route53.amazonaws.com", "route53", "us-east-1"}, std::move(http),
              std::move(credentials), std::move(hooks)) {}

    // API_CreateHostedZone.html
    HostedZone CreateHostedZone(const std::string& domain, const std::string& callerReference,
        const std::string& comment) override {
        pugi::xml_document request;
        pugi::xml_node root = Xml::NewRequest(request, "CreateHostedZoneRequest", kNamespace);
        Xml::AddText(root, "Name", domain);
        Xml::AddText(root, "CallerReference", callerReference);
        Xml::AddText(root.append_child("HostedZoneConfig"), "Comment", comment);
        pugi::xml_document document;
        return ReadZone(Xml::Load(document,
            api_.Call("POST", std::string(kVersion) + "/hostedzone", Xml::TextOf(request)),
            "CreateHostedZoneResponse"));
    }

    // API_ListHostedZonesByName.html: the zones from `domain` on, so an exact match
    // comes first. A domain may have private zones under the same name.
    std::optional<HostedZone> FindHostedZone(const std::string& domain) override {
        pugi::xml_document document;
        const pugi::xml_node zones = Xml::Load(document,
            api_.Call("GET", std::string(kVersion) + "/hostedzonesbyname?dnsname=" +
                URLEncodeQueryValue(domain)),
            "ListHostedZonesByNameResponse").child("HostedZones");
        for (const pugi::xml_node& item : zones.children("HostedZone")) {
            if (ReadName(item.child_value("Name")) == domain &&
                !Xml::IsTrue(item.child("Config"), "PrivateZone")) {
                return HostedZone{WithoutPath(item.child_value("Id")), domain,
                    item.child_value("CallerReference"), {}};
            }
        }
        return std::nullopt;
    }

    // API_GetHostedZone.html
    HostedZone GetHostedZone(const std::string& id) override {
        pugi::xml_document document;
        return ReadZone(
            Xml::Load(document, api_.Call("GET", ZonePath(id)), "GetHostedZoneResponse"));
    }

    // API_DeleteHostedZone.html
    void DeleteHostedZone(const std::string& id) override { api_.Call("DELETE", ZonePath(id)); }

    // API_ListResourceRecordSets.html
    std::vector<Util::DnsRecordSet> ListRecords(const std::string& zoneId) override {
        std::vector<Util::DnsRecordSet> records;
        std::string query;
        while (true) {
            pugi::xml_document document;
            const pugi::xml_node root = Xml::Load(document,
                api_.Call("GET", ZonePath(zoneId) + "/rrset" + query),
                "ListResourceRecordSetsResponse");
            for (const pugi::xml_node& item :
                 root.child("ResourceRecordSets").children("ResourceRecordSet")) {
                records.push_back(ReadRecord(item));
            }
            if (!Xml::IsTrue(root, "IsTruncated")) {
                return records;
            }
            query = "?name=" + URLEncodeQueryValue(root.child_value("NextRecordName")) +
                "&type=" + URLEncodeQueryValue(root.child_value("NextRecordType"));
            const std::string identifier = root.child_value("NextRecordIdentifier");
            if (!identifier.empty()) {
                query += "&identifier=" + URLEncodeQueryValue(identifier);
            }
        }
    }

    // API_ChangeResourceRecordSets.html
    std::string ChangeRecords(const std::string& zoneId,
        const std::vector<RecordChange>& changes, const std::string& comment) override {
        pugi::xml_document request;
        pugi::xml_node batch =
            Xml::NewRequest(request, "ChangeResourceRecordSetsRequest", kNamespace)
                .append_child("ChangeBatch");
        Xml::AddText(batch, "Comment", comment);
        pugi::xml_node list = batch.append_child("Changes");
        for (const RecordChange& change : changes) {
            pugi::xml_node item = list.append_child("Change");
            Xml::AddText(item, "Action",
                change.action == RecordChange::Action::Delete ? "DELETE" : "UPSERT");
            AddRecord(item, change.record);
        }
        pugi::xml_document document;
        return WithoutPath(Xml::Load(document,
            api_.Call("POST", ZonePath(zoneId) + "/rrset", Xml::TextOf(request)),
            "ChangeResourceRecordSetsResponse").child("ChangeInfo").child_value("Id"));
    }

    // API_GetChange.html
    bool IsChangeLive(const std::string& changeId) override {
        pugi::xml_document document;
        const pugi::xml_node info = Xml::Load(document,
            api_.Call("GET", std::string(kVersion) + "/change/" + WithoutPath(changeId)),
            "GetChangeResponse").child("ChangeInfo");
        return std::string_view(info.child_value("Status")) == "INSYNC";
    }

private:
    AwsApi api_;
};

}  // namespace

Route53ClientPtr MakeRoute53Client(Http::HttpClientPtr http,
    std::shared_ptr<CredentialChain> credentials, AwsApi::Hooks hooks) {
    return std::make_shared<HttpRoute53Client>(
        std::move(http), std::move(credentials), std::move(hooks));
}

}  // namespace Aws
