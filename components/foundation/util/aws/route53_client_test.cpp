#include "route53_client.h"

#include <gtest/gtest.h>

#include "util/aws/aws_client_test_util.h"

namespace Aws {
namespace {

// The answers are the API reference's own examples.
constexpr const char* kZone = R"(<HostedZone>
      <Id>/hostedzone/Z1PA6795UKMFR9</Id>
      <Name>example.com.</Name>
      <CallerReference>myUniqueIdentifier</CallerReference>
      <Config>
         <Comment>This is my first hosted zone.</Comment>
         <PrivateZone>false</PrivateZone>
      </Config>
      <ResourceRecordSetCount>2</ResourceRecordSetCount>
   </HostedZone>)";
constexpr const char* kDelegationSet = R"(<DelegationSet>
      <NameServers>
         <NameServer>ns-2048.awsdns-64.com</NameServer>
         <NameServer>ns-2049.awsdns-65.net</NameServer>
         <NameServer>ns-2050.awsdns-66.org</NameServer>
         <NameServer>ns-2051.awsdns-67.co.uk</NameServer>
      </NameServers>
   </DelegationSet>)";

std::string Answer(const std::string& root, const std::string& inside) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<" + root +
        " xmlns=\"https://route53.amazonaws.com/doc/2013-04-01/\">" + inside + "</" + root + ">";
}

Route53ClientPtr MakeClient(Testing::Wire& wire) {
    return MakeRoute53Client(wire.http, wire.Credentials(), wire.Hooks());
}

TEST(Route53ClientTest, CreatesAHostedZone) {
    Testing::Wire wire;
    wire.Answer(201, Answer("CreateHostedZoneResponse", std::string(kZone) + kDelegationSet));
    const HostedZone zone =
        MakeClient(wire)->CreateHostedZone("example.com", "myUniqueIdentifier", "For a site");
    EXPECT_EQ(zone.id, "Z1PA6795UKMFR9");
    EXPECT_EQ(zone.name, "example.com");
    EXPECT_EQ(zone.callerReference, "myUniqueIdentifier");
    ASSERT_EQ(zone.nameServers.size(), 4u);
    EXPECT_EQ(zone.nameServers[3], "ns-2051.awsdns-67.co.uk");
    EXPECT_EQ(wire.Request().method, "POST");
    EXPECT_EQ(wire.Request().url, "https://route53.amazonaws.com/2013-04-01/hostedzone");
    EXPECT_EQ(wire.Request().body,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<CreateHostedZoneRequest xmlns=\"https://route53.amazonaws.com/doc/2013-04-01/\">"
        "<Name>example.com</Name><CallerReference>myUniqueIdentifier</CallerReference>"
        "<HostedZoneConfig><Comment>For a site</Comment></HostedZoneConfig>"
        "</CreateHostedZoneRequest>");
}

TEST(Route53ClientTest, FindsOnlyThePublicZoneOfExactlyThatName) {
    Testing::Wire wire;
    std::string privateZone = kZone;
    privateZone.replace(privateZone.find("false"), 5, "true");
    wire.Answer(200, Answer("ListHostedZonesByNameResponse",
        "<HostedZones>" + privateZone + kZone + "</HostedZones>"));
    wire.Answer(200, Answer("ListHostedZonesByNameResponse",
        std::string("<HostedZones>") + kZone + "</HostedZones>"));
    const Route53ClientPtr client = MakeClient(wire);
    const auto found = client->FindHostedZone("example.com");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->id, "Z1PA6795UKMFR9");
    EXPECT_EQ(wire.Request().url,
        "https://route53.amazonaws.com/2013-04-01/hostedzonesbyname?dnsname=example.com");
    EXPECT_FALSE(client->FindHostedZone("another.com").has_value())
        << "the list starts at the name, and goes on past it";
}

TEST(Route53ClientTest, GetsAndDeletesAHostedZone) {
    Testing::Wire wire;
    wire.Answer(200, Answer("GetHostedZoneResponse", std::string(kZone) + kDelegationSet));
    wire.Answer(200, Answer("DeleteHostedZoneResponse", ""));
    const Route53ClientPtr client = MakeClient(wire);
    EXPECT_EQ(client->GetHostedZone("Z1PA6795UKMFR9").nameServers.size(), 4u);
    client->DeleteHostedZone("Z1PA6795UKMFR9");
    EXPECT_EQ(wire.Request(1).method, "DELETE");
    EXPECT_EQ(wire.Request(1).url,
        "https://route53.amazonaws.com/2013-04-01/hostedzone/Z1PA6795UKMFR9");
}

TEST(Route53ClientTest, ListsEveryPageOfRecords) {
    Testing::Wire wire;
    wire.Answer(200, Answer("ListResourceRecordSetsResponse", R"(<ResourceRecordSets>
        <ResourceRecordSet><Name>example.com.</Name><Type>SOA</Type><TTL>900</TTL>
        <ResourceRecords><ResourceRecord>
        <Value>ns-2048.awsdns-64.net. hostmaster.awsdns.com. 1 7200 900 1209600 86400</Value>
        </ResourceRecord></ResourceRecords></ResourceRecordSet></ResourceRecordSets>
        <IsTruncated>true</IsTruncated><MaxItems>1</MaxItems>
        <NextRecordName>\052.example.com.</NextRecordName><NextRecordType>A</NextRecordType>)"));
    wire.Answer(200, Answer("ListResourceRecordSetsResponse", R"(<ResourceRecordSets>
        <ResourceRecordSet><Name>\052.example.com.</Name><Type>A</Type>
        <AliasTarget><HostedZoneId>Z2FDTNDATAQYW2</HostedZoneId>
        <DNSName>d111111abcdef8.cloudfront.net.</DNSName>
        <EvaluateTargetHealth>false</EvaluateTargetHealth></AliasTarget></ResourceRecordSet>
        </ResourceRecordSets><IsTruncated>false</IsTruncated><MaxItems>1</MaxItems>)"));
    const auto records = MakeClient(wire)->ListRecords("Z1");
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[0].type, "SOA");
    EXPECT_EQ(records[0].ttlSeconds, 900);
    EXPECT_EQ(records[0].values.size(), 1u);
    EXPECT_EQ(records[1].name, "*.example.com");
    EXPECT_EQ(records[1].aliasDnsName, "d111111abcdef8.cloudfront.net");
    EXPECT_EQ(records[1].aliasHostedZoneId, kCloudFrontAliasZone);
    EXPECT_EQ(wire.Request(0).url,
        "https://route53.amazonaws.com/2013-04-01/hostedzone/Z1/rrset");
    EXPECT_EQ(wire.Request(1).url, "https://route53.amazonaws.com/2013-04-01/hostedzone/Z1/"
        "rrset?name=%5C052.example.com.&type=A");
}

TEST(Route53ClientTest, ChangesRecordsInOneBatch) {
    Testing::Wire wire;
    wire.Answer(200, Answer("ChangeResourceRecordSetsResponse",
        "<ChangeInfo><Id>/change/C2682N5HXP0BZ4</Id><Status>PENDING</Status></ChangeInfo>"));
    const std::string id = MakeClient(wire)->ChangeRecords("Z1",
        {{RecordChange::Action::Delete,
             {"www.example.com", "CNAME", 60, {"old.example."}, "", ""}},
            {RecordChange::Action::Upsert, {"www.example.com", "A", 300, {},
                "d111111abcdef8.cloudfront.net", std::string(kCloudFrontAliasZone)}}}, "A site");
    EXPECT_EQ(id, "C2682N5HXP0BZ4");
    EXPECT_EQ(wire.Request().body,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<ChangeResourceRecordSetsRequest "
        "xmlns=\"https://route53.amazonaws.com/doc/2013-04-01/\">"
        "<ChangeBatch><Comment>A site</Comment><Changes>"
        "<Change><Action>DELETE</Action><ResourceRecordSet><Name>www.example.com</Name>"
        "<Type>CNAME</Type><TTL>60</TTL><ResourceRecords><ResourceRecord>"
        "<Value>old.example.</Value></ResourceRecord></ResourceRecords></ResourceRecordSet>"
        "</Change><Change><Action>UPSERT</Action><ResourceRecordSet>"
        "<Name>www.example.com</Name><Type>A</Type><AliasTarget>"
        "<HostedZoneId>Z2FDTNDATAQYW2</HostedZoneId>"
        "<DNSName>d111111abcdef8.cloudfront.net</DNSName>"
        "<EvaluateTargetHealth>false</EvaluateTargetHealth></AliasTarget></ResourceRecordSet>"
        "</Change></Changes></ChangeBatch></ChangeResourceRecordSetsRequest>");
}

TEST(Route53ClientTest, KnowsWhenAChangeIsLive) {
    Testing::Wire wire;
    for (const char* status : {"PENDING", "INSYNC"}) {
        wire.Answer(200, Answer("GetChangeResponse",
            "<ChangeInfo><Id>C2682N5HXP0BZ4</Id><Status>" + std::string(status) +
                "</Status></ChangeInfo>"));
    }
    const Route53ClientPtr client = MakeClient(wire);
    EXPECT_FALSE(client->IsChangeLive("/change/C2682N5HXP0BZ4"));
    EXPECT_TRUE(client->IsChangeLive("C2682N5HXP0BZ4"));
    EXPECT_EQ(wire.Request().url,
        "https://route53.amazonaws.com/2013-04-01/change/C2682N5HXP0BZ4");
}

}  // namespace
}  // namespace Aws
