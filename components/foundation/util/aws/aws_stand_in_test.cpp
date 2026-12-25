#include "aws_stand_in.h"

#include <filesystem>
#include <map>
#include <stdexcept>

#include <gtest/gtest.h>

namespace Aws {
namespace {

DistributionTenant NewTenant(const std::string& name, const std::string& domain) {
    DistributionTenant tenant;
    tenant.name = name;
    tenant.distributionId = "E1TEMPLATE";
    tenant.connectionGroupId = "cg_1";
    tenant.domains = {{domain, "", ""}};
    return tenant;
}

template <class Call>
std::string RefusalCode(Call&& call) {
    try {
        call();
    } catch (const AwsError& error) {
        return error.Code();
    }
    return "not refused";
}

Util::EnvironmentReader Environment(std::map<std::string, std::string> values) {
    return [values = std::move(values)](const std::string& name) -> std::optional<std::string> {
        const auto found = values.find(name);
        return found == values.end() ? std::nullopt : std::optional(found->second);
    };
}

TEST(AwsStandInTest, IsRefusedInProduction) {
    EXPECT_TRUE(StandInRequested(Environment({{"HONUWARE_AWS_STAND_IN", "1"}})));
    EXPECT_FALSE(StandInRequested(Environment({{"HONUWARE_AWS_STAND_IN", "0"}})));
    EXPECT_FALSE(StandInRequested(Environment({})));
    EXPECT_THROW(RefuseStandInInProduction(true, Environment({{"HONUWARE_AWS_STAND_IN", "1"}})),
        std::runtime_error);
    EXPECT_NO_THROW(RefuseStandInInProduction(true, Environment({})));
    EXPECT_NO_THROW(
        RefuseStandInInProduction(false, Environment({{"HONUWARE_AWS_STAND_IN", "1"}})));
}

TEST(AwsStandInTest, KeepsDistributionTenantsByTheSameRulesAsCloudFront) {
    StandInAws aws;
    EXPECT_FALSE(aws.GetDistributionTenant("site-acme").has_value());
    const DistributionTenant made =
        aws.CreateDistributionTenant(NewTenant("site-acme", "acme.clients.example"));
    EXPECT_TRUE(made.IsDeployed());
    EXPECT_EQ(aws.GetDistributionTenant("site-acme"), made);
    EXPECT_EQ(aws.GetDistributionTenant(made.id), made);
    EXPECT_EQ(RefusalCode([&] {
        aws.CreateDistributionTenant(NewTenant("site-acme", "other.example"));
    }), "EntityAlreadyExists");
    EXPECT_EQ(RefusalCode([&] {
        aws.CreateDistributionTenant(NewTenant("site-birch", "acme.clients.example"));
    }), "CNAMEAlreadyExists");

    DistributionTenant off = made;
    off.enabled = false;
    EXPECT_FALSE(aws.UpdateDistributionTenant(off, std::nullopt).enabled);
    EXPECT_EQ(RefusalCode([&] { aws.UpdateDistributionTenant(off, std::nullopt); }),
        "PreconditionFailed") << "an old version";
    aws.SetControl("deployed", false);
    EXPECT_FALSE(aws.GetDistributionTenant("site-acme")->IsDeployed());
    EXPECT_EQ(aws.CountCalls("CreateDistributionTenant"), 3);
    EXPECT_FALSE(aws.GetConnectionGroup("cg_1").routingEndpoint.empty());
}

TEST(AwsStandInTest, GivesACertificateWhenItIsToldTo) {
    StandInAws aws;
    DistributionTenant tenant =
        aws.CreateDistributionTenant(NewTenant("site-acme", "acme.clients.example"));
    EXPECT_FALSE(aws.GetManagedCertificateDetails(tenant.id).has_value());
    aws.SetControl("dns_ready", Json::JsonArray{"www.acme.example"});
    EXPECT_TRUE(aws.VerifyDnsConfiguration(tenant.id, "www.acme.example").PointsHere());
    EXPECT_FALSE(aws.VerifyDnsConfiguration(tenant.id, "acme.example").PointsHere());

    aws.SetControl("certificate", std::string(kCertificatePending));
    tenant.domains.push_back({"acme.example", "", ""});
    EXPECT_EQ(RefusalCode([&] { aws.UpdateDistributionTenant(tenant, std::nullopt); }),
        "InvalidArgument") << "nothing covers it";
    tenant = aws.UpdateDistributionTenant(tenant, ManagedCertificateRequest{});
    ManagedCertificate certificate = *aws.GetManagedCertificateDetails(tenant.id);
    EXPECT_EQ(certificate.status, kCertificatePending);
    ASSERT_EQ(certificate.tokens.size(), 1u);
    EXPECT_EQ(certificate.tokens[0].domain, "acme.example");
    EXPECT_EQ(RefusalCode([&] {
        aws.UpdateDistributionTenant(tenant, ManagedCertificateRequest{});
    }), "InvalidArgument") << "one pending request at a time";
    tenant.certificateArn = certificate.arn;
    EXPECT_EQ(RefusalCode([&] { aws.UpdateDistributionTenant(tenant, std::nullopt); }),
        "InvalidArgument") << "not issued yet";

    aws.SetControl("certificate", std::string(kCertificateIssued));
    EXPECT_EQ(aws.GetManagedCertificateDetails(tenant.id)->status, kCertificateIssued);
    tenant = aws.UpdateDistributionTenant(tenant, std::nullopt);
    EXPECT_EQ(tenant.domains[1].status, "active");
}

TEST(AwsStandInTest, KeepsZonesAndTheirRecords) {
    StandInAws aws;
    const HostedZone zone = aws.CreateHostedZone("acme.example", "job-1", "");
    EXPECT_EQ(zone.nameServers.size(), 4u);
    EXPECT_EQ(RefusalCode([&] { aws.CreateHostedZone("acme.example", "job-1", ""); }),
        "HostedZoneAlreadyExists");
    EXPECT_EQ(aws.FindHostedZone("acme.example")->id, zone.id);
    EXPECT_FALSE(aws.FindHostedZone("other.example").has_value());
    EXPECT_EQ(aws.GetHostedZone(zone.id).nameServers, zone.nameServers);

    const Util::DnsRecordSet cname{"www.acme.example", "CNAME", 300, {"old.example."}, "", ""};
    Util::DnsRecordSet address{"www.acme.example", "A", 300, {}, "cdn.example", "ZONE"};
    const std::string change =
        aws.ChangeRecords(zone.id, {{RecordChange::Action::Upsert, cname}}, "");
    EXPECT_TRUE(aws.IsChangeLive(change));
    aws.SetControl("change_live", false);
    EXPECT_FALSE(aws.IsChangeLive(change));
    EXPECT_EQ(RefusalCode([&] {
        aws.ChangeRecords(zone.id, {{RecordChange::Action::Upsert, address}}, "");
    }), "InvalidChangeBatch") << "beside a CNAME";
    aws.ChangeRecords(zone.id, {{RecordChange::Action::Delete, cname},
        {RecordChange::Action::Upsert, address}}, "");
    ASSERT_EQ(aws.ListRecords(zone.id).size(), 2u);
    EXPECT_EQ(aws.ListRecords(zone.id)[1], address);

    EXPECT_EQ(RefusalCode([&] { aws.DeleteHostedZone(zone.id); }), "HostedZoneNotEmpty");
    aws.ChangeRecords(zone.id, {{RecordChange::Action::Delete, address}}, "");
    aws.DeleteHostedZone(zone.id);
    EXPECT_EQ(RefusalCode([&] { aws.GetHostedZone(zone.id); }), "NoSuchHostedZone");
}

TEST(AwsStandInTest, FailsWhenItIsToldTo) {
    StandInAws aws;
    aws.FailNext("CreateDistributionTenant", 403, "AccessDenied", "Not allowed.");
    EXPECT_EQ(RefusalCode([&] {
        aws.CreateDistributionTenant(NewTenant("site-acme", "acme.clients.example"));
    }), "AccessDenied");
    EXPECT_FALSE(aws.GetDistributionTenant("site-acme").has_value());

    // Its work is done, and only the answer is lost.
    aws.FailNext("CreateDistributionTenant", 503, "ServiceUnavailable", "Try later.", 1, true);
    EXPECT_EQ(RefusalCode([&] {
        aws.CreateDistributionTenant(NewTenant("site-acme", "acme.clients.example"));
    }), "ServiceUnavailable");
    EXPECT_TRUE(aws.GetDistributionTenant("site-acme").has_value());

    EXPECT_TRUE(aws.SiteIsHealthy("acme.clients.example"));
    aws.SetControl("site_healthy", false);
    EXPECT_FALSE(aws.SiteIsHealthy("acme.clients.example"));
}

TEST(AwsStandInTest, KeepsItsStateInAFileOthersCanChange) {
    const std::string path =
        (std::filesystem::temp_directory_path() / "honuware_aws_stand_in_test.json").string();
    std::filesystem::remove(path);
    {
        StandInAws worker(path);
        worker.CreateDistributionTenant(NewTenant("site-acme", "acme.clients.example"));
        StandInAws(path).SetControl("public_dns", Json::JsonArray{Json::JsonObject{
            {"name", "acme.example"}, {"type", "MX"},
            {"values", Json::JsonArray{"10 mx.example."}}}});
        ASSERT_TRUE(worker.Lookup("acme.example", "MX").has_value());
        EXPECT_EQ(worker.Lookup("acme.example", "MX")->values.at(0), "10 mx.example.");
        EXPECT_FALSE(worker.Lookup("acme.example", "TXT").has_value());
        StandInAws(path).SetControl("public_dns", Json::JsonArray{
            Json::JsonObject{{"name", "*.acme.example"}, {"type", "A"},
                {"values", Json::JsonArray{std::string("192.0.2.10")}}},
            Json::JsonObject{{"name", "mail.acme.example"}, {"type", "TXT"},
                {"values", Json::JsonArray{std::string("\"x\"")}}}});
        EXPECT_EQ(worker.Lookup("a.b.acme.example", "A")->name, "a.b.acme.example");
        EXPECT_FALSE(worker.Lookup("mail.acme.example", "A").has_value())
            << "a wildcard says nothing for a name that has a record";
        EXPECT_FALSE(worker.Lookup("acme.example", "A").has_value());
    }
    EXPECT_TRUE(StandInAws(path).GetDistributionTenant("site-acme").has_value());
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace Aws
