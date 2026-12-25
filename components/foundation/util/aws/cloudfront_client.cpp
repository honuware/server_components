#include "cloudfront_client.h"

#include <algorithm>

#include "util/aws/aws_xml.h"
#include "util/types.h"

namespace Aws {
namespace {

// Each call below names the page it was written from (read 12/25/2026), under
// https://docs.aws.amazon.com/cloudfront/latest/APIReference/
constexpr const char* kVersion = "/2020-05-31";
constexpr const char* kNamespace = "http://cloudfront.amazonaws.com/doc/2020-05-31/";

DistributionTenant ReadTenant(const Http::HttpResponse& response) {
    pugi::xml_document document;
    const pugi::xml_node root = Xml::Load(document, response, "DistributionTenant");
    DistributionTenant tenant;
    tenant.id = root.child_value("Id");
    tenant.name = root.child_value("Name");
    tenant.distributionId = root.child_value("DistributionId");
    tenant.connectionGroupId = root.child_value("ConnectionGroupId");
    tenant.etag = HeaderOf(response, "etag");
    tenant.status = root.child_value("Status");
    tenant.enabled = Xml::IsTrue(root, "Enabled");
    for (const pugi::xml_node& item : root.child("Domains").children("DomainResult")) {
        tenant.domains.push_back({item.child_value("Domain"), item.child_value("ServeOn"),
            item.child_value("Status")});
    }
    const pugi::xml_node custom = root.child("Customizations");
    tenant.certificateArn = custom.child("Certificate").child_value("Arn");
    tenant.webAclAction = custom.child("WebAcl").child_value("Action");
    tenant.webAclArn = custom.child("WebAcl").child_value("Arn");
    const pugi::xml_node geo = custom.child("GeoRestrictions");
    tenant.geoRestrictionType = geo.child_value("RestrictionType");
    for (const pugi::xml_node& location : geo.child("Locations").children("Location")) {
        tenant.geoLocations.push_back(location.child_value());
    }
    for (const pugi::xml_node& item : root.child("Parameters").children("Parameter")) {
        tenant.parameters.emplace_back(item.child_value("Name"), item.child_value("Value"));
    }
    return tenant;
}

void AddCustomizations(pugi::xml_node request, const DistributionTenant& tenant) {
    if (tenant.certificateArn.empty() && tenant.webAclAction.empty() &&
        tenant.geoRestrictionType.empty()) {
        return;
    }
    pugi::xml_node custom = request.append_child("Customizations");
    if (!tenant.certificateArn.empty()) {
        Xml::AddText(custom.append_child("Certificate"), "Arn", tenant.certificateArn);
    }
    if (!tenant.geoRestrictionType.empty()) {
        pugi::xml_node geo = custom.append_child("GeoRestrictions");
        if (!tenant.geoLocations.empty()) {
            pugi::xml_node locations = geo.append_child("Locations");
            for (const std::string& location : tenant.geoLocations) {
                Xml::AddText(locations, "Location", location);
            }
        }
        Xml::AddText(geo, "RestrictionType", tenant.geoRestrictionType);
    }
    if (!tenant.webAclAction.empty()) {
        pugi::xml_node acl = custom.append_child("WebAcl");
        Xml::AddText(acl, "Action", tenant.webAclAction);
        Xml::AddTextUnlessEmpty(acl, "Arn", tenant.webAclArn);
    }
}

// CreateDistributionTenantRequest and UpdateDistributionTenantRequest are the same
// but for the name, in the order the reference gives them.
std::string TenantRequest(const DistributionTenant& tenant,
    const std::optional<ManagedCertificateRequest>& certificate, bool isNew) {
    pugi::xml_document document;
    pugi::xml_node request = Xml::NewRequest(document,
        isNew ? "CreateDistributionTenantRequest" : "UpdateDistributionTenantRequest",
        kNamespace);
    Xml::AddTextUnlessEmpty(request, "ConnectionGroupId", tenant.connectionGroupId);
    AddCustomizations(request, tenant);
    Xml::AddText(request, "DistributionId", tenant.distributionId);
    pugi::xml_node domains = request.append_child("Domains");
    for (const TenantDomain& domain : tenant.domains) {
        pugi::xml_node item = domains.append_child("DomainItem");
        Xml::AddText(item, "Domain", domain.domain);
        Xml::AddTextUnlessEmpty(item, "ServeOn", domain.serveOn);
    }
    Xml::AddText(request, "Enabled", tenant.enabled ? "true" : "false");
    if (certificate) {
        pugi::xml_node item = request.append_child("ManagedCertificateRequest");
        Xml::AddTextUnlessEmpty(item, "PrimaryDomainName", certificate->primaryDomainName);
        Xml::AddText(item, "ValidationTokenHost", certificate->validationTokenHost);
    }
    if (isNew) {
        Xml::AddText(request, "Name", tenant.name);
    }
    if (!tenant.parameters.empty()) {
        pugi::xml_node parameters = request.append_child("Parameters");
        for (const auto& [name, value] : tenant.parameters) {
            pugi::xml_node item = parameters.append_child("Parameter");
            Xml::AddText(item, "Name", name);
            Xml::AddText(item, "Value", value);
        }
    }
    return Xml::TextOf(document);
}

std::string Path(const char* kind, const std::string& identifier) {
    return std::string(kVersion) + "/" + kind + "/" + URLEncodeQueryValue(identifier);
}

class HttpCloudFrontClient : public CloudFrontClient {
public:
    HttpCloudFrontClient(Http::HttpClientPtr http, std::shared_ptr<CredentialChain> credentials,
        AwsApi::Hooks hooks)
        : api_({"cloudfront.amazonaws.com", "cloudfront", "us-east-1"}, std::move(http),
              std::move(credentials), std::move(hooks)) {}

    // API_CreateDistributionTenant.html
    DistributionTenant CreateDistributionTenant(const DistributionTenant& tenant) override {
        return ReadTenant(api_.Call("POST", std::string(kVersion) + "/distribution-tenant",
            TenantRequest(tenant, std::nullopt, /*isNew=*/true)));
    }

    // API_GetDistributionTenant.html
    std::optional<DistributionTenant> GetDistributionTenant(
        const std::string& identifier) override {
        const auto response = GetIfThere(Path("distribution-tenant", identifier));
        return response ? std::optional(ReadTenant(*response)) : std::nullopt;
    }

    // API_UpdateDistributionTenant.html
    DistributionTenant UpdateDistributionTenant(const DistributionTenant& tenant,
        const std::optional<ManagedCertificateRequest>& request) override {
        return ReadTenant(api_.Call("PUT", Path("distribution-tenant", tenant.id),
            TenantRequest(tenant, request, /*isNew=*/false), {{"if-match", tenant.etag}}));
    }

    // API_GetConnectionGroup.html
    ConnectionGroup GetConnectionGroup(const std::string& identifier) override {
        pugi::xml_document document;
        const pugi::xml_node root = Xml::Load(document,
            api_.Call("GET", Path("connection-group", identifier)), "ConnectionGroup");
        return {root.child_value("Id"), root.child_value("RoutingEndpoint")};
    }

    // API_GetManagedCertificateDetails.html
    std::optional<ManagedCertificate> GetManagedCertificateDetails(
        const std::string& tenantIdentifier) override {
        const auto response = GetIfThere(Path("managed-certificate", tenantIdentifier));
        if (!response) {
            return std::nullopt;
        }
        pugi::xml_document document;
        const pugi::xml_node root = Xml::Load(document, *response, "ManagedCertificateDetails");
        ManagedCertificate certificate;
        certificate.arn = root.child_value("CertificateArn");
        certificate.status = root.child_value("CertificateStatus");
        for (const pugi::xml_node& item :
             root.child("ValidationTokenDetails").children("ValidationTokenDetail")) {
            certificate.tokens.push_back({item.child_value("Domain"),
                item.child_value("RedirectFrom"), item.child_value("RedirectTo")});
        }
        return certificate.arn.empty() ? std::nullopt : std::optional(certificate);
    }

    // API_VerifyDnsConfiguration.html
    DomainDnsStatus VerifyDnsConfiguration(
        const std::string& tenantIdentifier, const std::string& domain) override {
        pugi::xml_document request;
        pugi::xml_node root =
            Xml::NewRequest(request, "VerifyDnsConfigurationRequest", kNamespace);
        Xml::AddText(root, "Domain", domain);
        Xml::AddText(root, "Identifier", tenantIdentifier);
        const Http::HttpResponse response = api_.Call("POST",
            std::string(kVersion) + "/verify-dns-configuration", Xml::TextOf(request));
        pugi::xml_document document;
        const pugi::xml_node list =
            Xml::Load(document, response, "VerifyDnsConfigurationResult")
                .child("DnsConfigurationList");
        for (const pugi::xml_node& item : list.children("DnsConfiguration")) {
            if (item.child_value("Domain") == domain) {
                return {domain, item.child_value("Status"), item.child_value("Reason")};
            }
        }
        return {domain, "unknown-configuration", ""};
    }

private:
    std::optional<Http::HttpResponse> GetIfThere(const std::string& path) {
        try {
            return api_.Call("GET", path);
        } catch (const AwsError& error) {
            if (error.GetKind() == AwsError::Kind::NotFound) return std::nullopt;
            throw;
        }
    }

    AwsApi api_;
};

}  // namespace

bool DistributionTenant::HasDomain(std::string_view domain) const {
    return std::any_of(domains.begin(), domains.end(),
        [&](const TenantDomain& item) { return item.domain == domain; });
}

CloudFrontClientPtr MakeCloudFrontClient(Http::HttpClientPtr http,
    std::shared_ptr<CredentialChain> credentials, AwsApi::Hooks hooks) {
    return std::make_shared<HttpCloudFrontClient>(
        std::move(http), std::move(credentials), std::move(hooks));
}

}  // namespace Aws
