#include "cloudfront_client.h"

#include <gtest/gtest.h>

#include "util/aws/aws_client_test_util.h"

namespace Aws {
namespace {

// The shapes are the API reference's "Response Syntax" of each call, with values
// of the kind it describes in place of "string".
constexpr const char* kTenantAnswer = R"(<?xml version="1.0" encoding="UTF-8"?>
<DistributionTenant xmlns="http://cloudfront.amazonaws.com/doc/2020-05-31/">
   <Arn>arn:aws:cloudfront::123456789012:distribution-tenant/dt_1</Arn>
   <ConnectionGroupId>cg_1</ConnectionGroupId>
   <CreatedTime>2026-12-25T10:00:00Z</CreatedTime>
   <Customizations>
      <Certificate>
         <Arn>arn:aws:acm:us-east-1:123456789012:certificate/abc</Arn>
      </Certificate>
      <GeoRestrictions>
         <Locations>
            <Location>US</Location>
            <Location>CA</Location>
         </Locations>
         <RestrictionType>whitelist</RestrictionType>
      </GeoRestrictions>
      <WebAcl>
         <Action>override</Action>
         <Arn>arn:aws:wafv2:us-east-1:123456789012:global/webacl/x</Arn>
      </WebAcl>
   </Customizations>
   <DistributionId>E1TEMPLATE</DistributionId>
   <Domains>
      <DomainResult>
         <Domain>acme.clients.example</Domain>
         <Status>active</Status>
      </DomainResult>
      <DomainResult>
         <Domain>www.acme.example</Domain>
         <ServeOn>all</ServeOn>
         <Status>inactive</Status>
      </DomainResult>
   </Domains>
   <Enabled>true</Enabled>
   <Id>dt_1</Id>
   <LastModifiedTime>2026-12-25T10:00:00Z</LastModifiedTime>
   <Name>site-acme</Name>
   <Parameters>
      <Parameter>
         <Name>area</Name>
         <Value>a &amp; b</Value>
      </Parameter>
   </Parameters>
   <Status>Deployed</Status>
</DistributionTenant>)";

CloudFrontClientPtr MakeClient(Testing::Wire& wire) {
    return MakeCloudFrontClient(wire.http, wire.Credentials(), wire.Hooks());
}

TEST(CloudFrontClientTest, CreatesADistributionTenant) {
    Testing::Wire wire;
    wire.Answer(201, kTenantAnswer, "E3QWRUHEXAMPLE");
    DistributionTenant tenant;
    tenant.name = "site-acme";
    tenant.distributionId = "E1TEMPLATE";
    tenant.connectionGroupId = "cg_1";
    tenant.domains = {{"acme.clients.example", "", ""}};
    const DistributionTenant made = MakeClient(wire)->CreateDistributionTenant(tenant);
    EXPECT_EQ(made.id, "dt_1");
    EXPECT_EQ(made.etag, "E3QWRUHEXAMPLE");
    EXPECT_TRUE(made.IsDeployed());

    EXPECT_EQ(wire.Request().method, "POST");
    EXPECT_EQ(wire.Request().url,
        "https://cloudfront.amazonaws.com/2020-05-31/distribution-tenant");
    EXPECT_EQ(wire.Request().body,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<CreateDistributionTenantRequest "
        "xmlns=\"http://cloudfront.amazonaws.com/doc/2020-05-31/\">"
        "<ConnectionGroupId>cg_1</ConnectionGroupId>"
        "<DistributionId>E1TEMPLATE</DistributionId>"
        "<Domains><DomainItem><Domain>acme.clients.example</Domain></DomainItem></Domains>"
        "<Enabled>true</Enabled><Name>site-acme</Name>"
        "</CreateDistributionTenantRequest>");
}

TEST(CloudFrontClientTest, ReadsADistributionTenant) {
    Testing::Wire wire;
    wire.Answer(200, kTenantAnswer, "E3QWRUHEXAMPLE");
    const auto tenant = MakeClient(wire)->GetDistributionTenant("site-acme");
    EXPECT_EQ(wire.Request().url,
        "https://cloudfront.amazonaws.com/2020-05-31/distribution-tenant/site-acme");
    ASSERT_TRUE(tenant.has_value());
    EXPECT_EQ(tenant->connectionGroupId, "cg_1");
    EXPECT_EQ(tenant->distributionId, "E1TEMPLATE");
    EXPECT_TRUE(tenant->enabled);
    ASSERT_EQ(tenant->domains.size(), 2u);
    EXPECT_EQ(tenant->domains[1], (TenantDomain{"www.acme.example", "all", "inactive"}));
    EXPECT_TRUE(tenant->HasDomain("www.acme.example"));
    EXPECT_FALSE(tenant->HasDomain("acme.example"));
    EXPECT_EQ(tenant->certificateArn, "arn:aws:acm:us-east-1:123456789012:certificate/abc");
    EXPECT_EQ(tenant->geoLocations, (std::vector<std::string>{"US", "CA"}));
    ASSERT_EQ(tenant->parameters.size(), 1u);
    EXPECT_EQ(tenant->parameters[0].second, "a & b");
}

TEST(CloudFrontClientTest, ATenantThatIsNotThereIsNoError) {
    Testing::Wire wire;
    wire.AnswerError(404, "EntityNotFound", "The entity was not found.");
    EXPECT_FALSE(MakeClient(wire)->GetDistributionTenant("site-acme").has_value());
}

TEST(CloudFrontClientTest, AnUpdateSendsBackWhatAPersonSet) {
    Testing::Wire wire;
    wire.Answer(200, kTenantAnswer, "E1");
    wire.Answer(200, kTenantAnswer, "E2");
    const CloudFrontClientPtr client = MakeClient(wire);
    DistributionTenant tenant = *client->GetDistributionTenant("dt_1");
    tenant.enabled = false;
    ManagedCertificateRequest certificate;
    certificate.validationTokenHost = std::string(kTokenHostSelf);
    certificate.primaryDomainName = "www.acme.example";
    EXPECT_EQ(client->UpdateDistributionTenant(tenant, certificate).etag, "E2");

    EXPECT_EQ(wire.Request(1).method, "PUT");
    EXPECT_EQ(wire.Request(1).url,
        "https://cloudfront.amazonaws.com/2020-05-31/distribution-tenant/dt_1");
    EXPECT_EQ(wire.Request(1).headers.at("if-match"), "E1");
    EXPECT_EQ(wire.Request(1).body,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<UpdateDistributionTenantRequest "
        "xmlns=\"http://cloudfront.amazonaws.com/doc/2020-05-31/\">"
        "<ConnectionGroupId>cg_1</ConnectionGroupId>"
        "<Customizations><Certificate>"
        "<Arn>arn:aws:acm:us-east-1:123456789012:certificate/abc</Arn></Certificate>"
        "<GeoRestrictions><Locations><Location>US</Location><Location>CA</Location></Locations>"
        "<RestrictionType>whitelist</RestrictionType></GeoRestrictions>"
        "<WebAcl><Action>override</Action>"
        "<Arn>arn:aws:wafv2:us-east-1:123456789012:global/webacl/x</Arn></WebAcl>"
        "</Customizations>"
        "<DistributionId>E1TEMPLATE</DistributionId>"
        "<Domains><DomainItem><Domain>acme.clients.example</Domain></DomainItem>"
        "<DomainItem><Domain>www.acme.example</Domain><ServeOn>all</ServeOn></DomainItem>"
        "</Domains><Enabled>false</Enabled>"
        "<ManagedCertificateRequest><PrimaryDomainName>www.acme.example</PrimaryDomainName>"
        "<ValidationTokenHost>self-hosted</ValidationTokenHost></ManagedCertificateRequest>"
        "<Parameters><Parameter><Name>area</Name><Value>a &amp; b</Value></Parameter></Parameters>"
        "</UpdateDistributionTenantRequest>");
}

TEST(CloudFrontClientTest, FindsWhereDnsPoints) {
    Testing::Wire wire;
    wire.Answer(200, R"(<ConnectionGroup><Enabled>true</Enabled><Id>cg_1</Id>
        <IsDefault>true</IsDefault><Name>CreatedByCloudFront</Name>
        <RoutingEndpoint>d111111abcdef8.cloudfront.net</RoutingEndpoint>
        <Status>Deployed</Status></ConnectionGroup>)");
    EXPECT_EQ(MakeClient(wire)->GetConnectionGroup("cg_1").routingEndpoint,
        "d111111abcdef8.cloudfront.net");
    EXPECT_EQ(wire.Request().url,
        "https://cloudfront.amazonaws.com/2020-05-31/connection-group/cg_1");
}

TEST(CloudFrontClientTest, ReadsAManagedCertificateAndItsTokens) {
    Testing::Wire wire;
    wire.Answer(200, R"(<ManagedCertificateDetails>
        <CertificateArn>arn:aws:acm:us-east-1:123456789012:certificate/new</CertificateArn>
        <CertificateStatus>pending-validation</CertificateStatus>
        <ValidationTokenDetails><ValidationTokenDetail><Domain>acme.example</Domain>
        <RedirectFrom>acme.example/.well-known/pki-validation/x.txt</RedirectFrom>
        <RedirectTo>validation.example/x.txt</RedirectTo>
        </ValidationTokenDetail></ValidationTokenDetails>
        <ValidationTokenHost>self-hosted</ValidationTokenHost></ManagedCertificateDetails>)");
    wire.AnswerError(404, "EntityNotFound", "The entity was not found.");
    const CloudFrontClientPtr client = MakeClient(wire);
    const auto certificate = client->GetManagedCertificateDetails("dt_1");
    ASSERT_TRUE(certificate.has_value());
    EXPECT_EQ(certificate->status, kCertificatePending);
    ASSERT_EQ(certificate->tokens.size(), 1u);
    EXPECT_EQ(certificate->tokens[0], (ValidationToken{"acme.example",
        "acme.example/.well-known/pki-validation/x.txt", "validation.example/x.txt"}));
    EXPECT_FALSE(client->GetManagedCertificateDetails("dt_1").has_value());
}

TEST(CloudFrontClientTest, ChecksADomainsDns) {
    Testing::Wire wire;
    wire.Answer(200, R"(<VerifyDnsConfigurationResult><DnsConfigurationList><DnsConfiguration>
        <Domain>www.acme.example</Domain><Reason>No record</Reason>
        <Status>invalid-configuration</Status></DnsConfiguration></DnsConfigurationList>
        </VerifyDnsConfigurationResult>)");
    wire.Answer(200, "<VerifyDnsConfigurationResult/>");
    const CloudFrontClientPtr client = MakeClient(wire);
    const DomainDnsStatus status = client->VerifyDnsConfiguration("dt_1", "www.acme.example");
    EXPECT_FALSE(status.PointsHere());
    EXPECT_EQ(status.reason, "No record");
    EXPECT_NE(wire.Request().body.find(
        "<Domain>www.acme.example</Domain><Identifier>dt_1</Identifier>"), std::string::npos);
    EXPECT_FALSE(client->VerifyDnsConfiguration("dt_1", "www.acme.example").PointsHere())
        << "no answer about it isn't a yes";
}

TEST(CloudFrontClientTest, AnAnswerThatIsNotXmlMayPass) {
    Testing::Wire wire;
    wire.Answer(200, "not xml");
    try {
        MakeClient(wire)->GetConnectionGroup("cg_1");
        FAIL();
    } catch (const AwsError& error) {
        EXPECT_TRUE(error.MayPass());
    }
}

}  // namespace
}  // namespace Aws
