#include "site_job_config.h"

#include <memory>
#include <optional>
#include <stdexcept>

#include "util/aws/aws_credentials.h"
#include "util/aws/aws_stand_in.h"
#include "util/domain_name.h"
#include "util/logging.h"

namespace SiteJobs {
namespace {

constexpr int kDefaultDnsWaitDays = 30;
constexpr long kHealthTimeoutMilliseconds = 15000;

int DaysFrom(const std::optional<std::string>& text) {
    if (!text || text->size() > 3 ||
        text->find_first_not_of("0123456789") != std::string::npos) {
        return kDefaultDnsWaitDays;
    }
    const int days = std::stoi(*text);
    return days >= 1 && days <= 365 ? days : kDefaultDnsWaitDays;
}

void AskForHealth(Http::HttpClient& http, const std::string& domain) {
    Http::HttpRequest request;
    request.method = "GET";
    request.url = "https://" + domain + "/api/health";
    request.timeoutMilliseconds = kHealthTimeoutMilliseconds;
    request.maxResponseBytes = 1024 * 1024;
    request.webOnly = true;
    int status = 0;
    try {
        status = http.Execute(request).statusCode;
    } catch (const std::exception& error) {
        throw std::runtime_error(
            "https://" + domain + "/api/health didn't answer: " + error.what());
    }
    if (status != 200) {
        throw std::runtime_error(
            "https://" + domain + "/api/health answered " + std::to_string(status));
    }
}

}  // namespace

SiteJobConfig SiteJobConfig::FromEnvironment(const Util::EnvironmentReader& environment) {
    SiteJobConfig config;
    config.templateId = environment(kTemplateIdEnvVar).value_or("");
    config.connectionGroupId = environment(kConnectionGroupIdEnvVar).value_or("");
    config.platformDomain = environment(kPlatformDomainEnvVar).value_or("");
    config.dnsWaitDays = DaysFrom(environment(kDnsWaitDaysEnvVar));

    std::string missing;
    const auto need = [&](const char* name, const std::string& value) {
        if (value.empty()) {
            missing += (missing.empty() ? "" : ", ") + std::string(name);
        }
    };
    need(kTemplateIdEnvVar, config.templateId);
    need(kConnectionGroupIdEnvVar, config.connectionGroupId);
    need(kPlatformDomainEnvVar, config.platformDomain);
    if (!missing.empty()) {
        throw std::runtime_error("The site worker can't start without " + missing);
    }
    if (!Util::IsDomainName(config.platformDomain)) {
        throw std::runtime_error(std::string(kPlatformDomainEnvVar) +
            " isn't a domain: give it in lower case, with no scheme or trailing dot");
    }
    return config;
}

SiteServices MakeSiteServices(const Util::EnvironmentReader& environment,
    Http::HttpClientPtr http, bool productionMode) {
    Aws::RefuseStandInInProduction(productionMode, environment);
    SiteServices services;
    if (Aws::StandInRequested(environment)) {
        LogInfo() << "[site_jobs] event=configured aws=stand_in\n";
        const auto standIn = std::make_shared<Aws::StandInAws>(
            environment(Aws::kStandInFileEnvVar).value_or(""));
        services.cloudFront = standIn;
        services.route53 = standIn;
        services.publicDns = standIn;
        services.checkHealth = [standIn](const std::string& domain) {
            if (!standIn->SiteIsHealthy(domain)) {
                throw std::runtime_error("https://" + domain + "/api/health answered 503");
            }
        };
        return services;
    }
    LogInfo() << "[site_jobs] event=configured aws=real\n";
    const auto credentials = std::make_shared<Aws::CredentialChain>(http);
    services.cloudFront = Aws::MakeCloudFrontClient(http, credentials);
    services.route53 = Aws::MakeRoute53Client(http, credentials);
    services.publicDns = Util::MakePublicDns(http);
    services.checkHealth = [http](const std::string& domain) { AskForHealth(*http, domain); };
    return services;
}

}  // namespace SiteJobs
