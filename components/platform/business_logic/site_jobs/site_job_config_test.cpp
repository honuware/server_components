#include "site_job_config.h"

#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace SiteJobs {
namespace {

using Values = std::map<std::string, std::string>;

Util::EnvironmentReader Environment(Values values) {
    return [values = std::move(values)](const std::string& name) -> std::optional<std::string> {
        const auto found = values.find(name);
        return found == values.end() ? std::nullopt : std::optional(found->second);
    };
}

Values Complete() {
    return {{"HONUWARE_CLOUDFRONT_TEMPLATE_ID", "E1TEMPLATE"},
        {"HONUWARE_CLOUDFRONT_CONNECTION_GROUP_ID", "cg_1"},
        {"HONUWARE_PLATFORM_DOMAIN", "clients.example"}};
}

struct FakeHttp : Http::HttpClient {
    Http::HttpResponse Execute(const Http::HttpRequest& request) override {
        url = request.url;
        if (status == 0) throw std::runtime_error("no route to it");
        Http::HttpResponse response;
        response.statusCode = status;
        response.body = body;
        return response;
    }
    int status = 200;
    std::string body = R"({"display_name": "Acme Yoga"})";
    std::string url;
};

TEST(SiteJobConfigTest, ReadsTheEnvironment) {
    Values values = Complete();
    const SiteJobConfig config = SiteJobConfig::FromEnvironment(Environment(values));
    EXPECT_EQ(config.templateId, "E1TEMPLATE");
    EXPECT_EQ(config.connectionGroupId, "cg_1");
    EXPECT_EQ(config.platformDomain, "clients.example");
    EXPECT_EQ(config.dnsWaitDays, 30);
    const std::map<std::string, int> days = {{"7", 7}, {"365", 365}, {"366", 30}, {"0", 30},
        {"-1", 30}, {"soon", 30}, {"99999999999", 30}};
    for (const auto& [text, expected] : days) {
        values["HONUWARE_SITE_DNS_WAIT_DAYS"] = text;
        EXPECT_EQ(SiteJobConfig::FromEnvironment(Environment(values)).dnsWaitDays, expected)
            << text;
    }
}

TEST(SiteJobConfigTest, NamesEverythingThatIsMissing) {
    try {
        SiteJobConfig::FromEnvironment(Environment({}));
        FAIL() << "started with nothing set";
    } catch (const std::runtime_error& error) {
        const std::string message = error.what();
        for (const auto& [name, value] : Complete()) {
            EXPECT_NE(message.find(name), std::string::npos) << name;
        }
    }
    Values values = Complete();
    values["HONUWARE_PLATFORM_DOMAIN"] = "https://clients.example/";
    EXPECT_THROW(SiteJobConfig::FromEnvironment(Environment(values)), std::runtime_error);
}

TEST(SiteJobConfigTest, TheStandInIsNeverUsedInProduction) {
    const auto environment = Environment({{"HONUWARE_AWS_STAND_IN", "1"}});
    const auto http = std::make_shared<FakeHttp>();
    EXPECT_THROW(MakeSiteServices(environment, http, true), std::runtime_error);
    const SiteServices services = MakeSiteServices(environment, http, false);
    EXPECT_FALSE(services.cloudFront->GetDistributionTenant("site-acme").has_value());
    EXPECT_FALSE(services.route53->FindHostedZone("acme.example").has_value());
    EXPECT_FALSE(services.publicDns->Lookup("acme.example", "MX").has_value());
    EXPECT_NO_THROW(services.checkHealth("acme.clients.example"));
    EXPECT_EQ(http->url, "") << "nothing leaves the machine";
}

// /api/health answers for the whole server, whether it knows the site or not.
TEST(SiteJobConfigTest, AsksASiteForItsOwnDetailsAtItsAddress) {
    const auto http = std::make_shared<FakeHttp>();
    const SiteServices services = MakeSiteServices(Environment({}), http, true);
    EXPECT_NO_THROW(services.checkHealth("acme.clients.example"));
    EXPECT_EQ(http->url, "https://acme.clients.example/api/site_info");
    for (const char* body : {R"({"status": "ok", "db": "ok"})", "<html></html>", ""}) {
        http->body = body;
        EXPECT_THROW(services.checkHealth("acme.clients.example"), std::runtime_error) << body;
    }
    http->body = R"({"display_name": ""})";
    EXPECT_NO_THROW(services.checkHealth("acme.clients.example"));
    for (int status : {0, 404, 421, 503}) {
        http->status = status;
        EXPECT_THROW(services.checkHealth("acme.clients.example"), std::runtime_error) << status;
    }
}

}  // namespace
}  // namespace SiteJobs
