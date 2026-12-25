#include "site_job_requests.h"

#include <stdexcept>

#include <gtest/gtest.h>

namespace SiteJobs {
namespace {

CreateSiteRequest Acme() {
    CreateSiteRequest request;
    request.siteKey = "acme-yoga";
    request.displayName = "Acme Yoga";
    request.maxConnections = 3;
    request.settings = {{"mail_sender_name", "Acme Yoga"}};
    request.app = Json::JsonObject{{"administrator", "Pat"}};
    return request;
}

AddDomainRequest Domain(const std::string& domain) {
    AddDomainRequest request;
    request.siteKey = "acme";
    request.domain = domain;
    return request;
}

TEST(SiteJobRequestsTest, ANewSiteSurvivesJson) {
    const Json::Value json = ToJson(Acme());
    const CreateSiteRequest read = CreateSiteFromJson(json);
    EXPECT_EQ(ToJson(read).ToString(), json.ToString());
    EXPECT_EQ(read.siteKey, "acme-yoga");
    EXPECT_EQ(read.maxConnections, 3);
    EXPECT_EQ(read.settings, Acme().settings);
    EXPECT_NO_THROW(CheckCreateSite(read));
}

TEST(SiteJobRequestsTest, TheDatabaseIsNamedAfterTheSite) {
    CreateSiteRequest request = Acme();
    EXPECT_EQ(DatabaseNameOf(request), "tenant_acme_yoga");
    request.databaseName = "chosen";
    EXPECT_EQ(DatabaseNameOf(request), "chosen");
}

TEST(SiteJobRequestsTest, RefusesASiteThatCannotBeMade) {
    const auto refuses = [](auto change) {
        CreateSiteRequest request = Acme();
        change(request);
        EXPECT_THROW(CheckCreateSite(request), std::invalid_argument) << ToJson(request).ToString();
    };
    for (const char* key : {"", "Acme", "acme-", "-acme", "a.b", "www", "console"}) {
        refuses([&](CreateSiteRequest& request) { request.siteKey = key; });
    }
    refuses([](CreateSiteRequest& request) { request.siteKey = std::string(51, 'a'); });
    refuses([](CreateSiteRequest& request) { request.displayName = " "; });
    refuses([](CreateSiteRequest& request) { request.maxConnections = 0; });
    refuses([](CreateSiteRequest& request) { request.databaseName = "a\"; b"; });
    refuses([](CreateSiteRequest& request) { request.app = Json::JsonArray{}; });
}

TEST(SiteJobRequestsTest, RefusesASecretBecauseAJobIsKept) {
    for (const char* name : {"smtp_password", "stripe_secret", "square_access_token",
             "AWS_CREDENTIALS", "api_key", "maps_apikey"}) {
        EXPECT_TRUE(NamesASecret(name)) << name;
        CreateSiteRequest request = Acme();
        request.settings.emplace_back(name, "x");
        EXPECT_THROW(CheckCreateSite(request), std::invalid_argument) << name;
        request = Acme();
        request.app = Json::JsonObject{
            {"people", Json::JsonArray{Json::JsonObject{{name, "x"}}}}};
        EXPECT_THROW(CheckCreateSite(request), std::invalid_argument) << name << " further in";
    }
    EXPECT_FALSE(NamesASecret("mail_sender_name"));
    EXPECT_FALSE(NamesASecret("site_key"));
}

TEST(SiteJobRequestsTest, ADomainComesWithItsWww) {
    AddDomainRequest request = Domain("acme.example");
    EXPECT_EQ(request.Names(), (std::vector<std::string>{"www.acme.example", "acme.example"}));
    EXPECT_EQ(request.PrimaryName(), "www.acme.example");
    request.domain = "www.acme.example";
    EXPECT_EQ(request.BareDomain(), "acme.example");
    request.primary = "bare";
    EXPECT_EQ(request.Names(), (std::vector<std::string>{"acme.example", "www.acme.example"}));
    EXPECT_EQ(request.PrimaryName(), "acme.example");
    request.primary = "none";
    EXPECT_EQ(request.PrimaryName(), "");

    request = Domain("book.acme.example");
    request.alone = true;
    EXPECT_EQ(request.Names(), std::vector<std::string>{"book.acme.example"});
    EXPECT_EQ(request.PrimaryName(), "book.acme.example");
}

TEST(SiteJobRequestsTest, ADomainSurvivesJson) {
    AddDomainRequest request = Domain("acme.example");
    request.dnsMode = "route53";
    request.primary = "bare";
    request.hasWebsite = true;
    const AddDomainRequest read = AddDomainFromJson(ToJson(request));
    EXPECT_EQ(ToJson(read).ToString(), ToJson(request).ToString());
    EXPECT_TRUE(read.hasWebsite);
    EXPECT_FALSE(read.alone);
}

TEST(SiteJobRequestsTest, RefusesADomainThatCannotBeAdded) {
    EXPECT_NO_THROW(CheckAddDomain(Domain("acme.example"), "clients.example"));
    for (const char* domain : {"", "acme", "Acme.example", "https://acme.example", "10.0.0.1",
             "clients.example", "acme.clients.example"}) {
        EXPECT_THROW(CheckAddDomain(Domain(domain), "clients.example"), std::invalid_argument)
            << domain;
    }
    AddDomainRequest request = Domain("acme.example");
    request.dnsMode = "platform";
    EXPECT_THROW(CheckAddDomain(request, "clients.example"), std::invalid_argument);
    request = Domain("acme.example");
    request.primary = "both";
    EXPECT_THROW(CheckAddDomain(request, "clients.example"), std::invalid_argument);
    request = Domain("book.acme.example");
    request.alone = true;
    request.dnsMode = "route53";
    EXPECT_THROW(CheckAddDomain(request, "clients.example"), std::invalid_argument);
}

}  // namespace
}  // namespace SiteJobs
