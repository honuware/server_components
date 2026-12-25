#include "site_job_requests.h"

#include <algorithm>
#include <array>
#include <stdexcept>

#include "business_logic/tenancy/provisioning.h"
#include "util/domain_name.h"
#include "util/json_util.h"
#include "util/types.h"

namespace SiteJobs {
namespace {

// "tenant_" before it and "_9" after it still fit PostgreSQL's 63.
constexpr size_t kLongestSiteKey = 50;
constexpr size_t kLongestDatabaseName = 60;

// Names of the platform's own, or ones people would take for it.
constexpr std::array<std::string_view, 9> kReservedSiteKeys = {
    "www", "api", "admin", "mail", "platform", "console", "signin", "status", "support"};

bool StartsWith(std::string_view text, std::string_view start) {
    return text.substr(0, start.size()) == start;
}

bool EndsWith(std::string_view text, std::string_view end) {
    return text.size() >= end.size() && text.substr(text.size() - end.size()) == end;
}

// The name of the first secret in `value`, at any depth; empty when there's none.
std::string FindSecret(const Json::Value& value) {
    if (const auto* object = value.TryGet<Json::JsonObject>()) {
        for (const auto& [name, member] : *object) {
            if (NamesASecret(name)) return name;
            const std::string inner = FindSecret(member);
            if (!inner.empty()) return inner;
        }
    } else if (const auto* array = value.TryGet<Json::JsonArray>()) {
        for (const Json::Value& member : *array) {
            const std::string inner = FindSecret(member);
            if (!inner.empty()) return inner;
        }
    }
    return "";
}

// A name on the internet: "localhost" and an IPv4 address pass IsDomainName.
bool IsPublicName(const std::string& domain) {
    const size_t dot = domain.rfind('.');
    return Util::IsDomainName(domain) && dot != std::string::npos &&
        domain.find_first_not_of("0123456789", dot + 1) != std::string::npos;
}

}  // namespace

bool NamesASecret(std::string_view name) {
    const std::string lower = StringToLower(name);
    for (std::string_view part : {"password", "secret", "token", "credential"}) {
        if (lower.find(part) != std::string::npos) return true;
    }
    return EndsWith(lower, "key") && lower != "site_key";
}

Json::Value ToJson(const CreateSiteRequest& request) {
    Json::JsonArray settings;
    for (const auto& [name, value] : request.settings) {
        settings.push_back(Json::JsonObject{{"name", name}, {"value", value}});
    }
    return Json::JsonObject{{"site_key", request.siteKey},
        {"display_name", request.displayName}, {"database_name", request.databaseName},
        {"max_connections", request.maxConnections}, {"settings", settings},
        {"app", request.app}};
}

CreateSiteRequest CreateSiteFromJson(const Json::Value& value) {
    CreateSiteRequest request;
    request.siteKey = Json::TextMember(value, "site_key");
    request.displayName = Json::TextMember(value, "display_name");
    request.databaseName = Json::TextMember(value, "database_name");
    request.maxConnections = Json::IntMember(value, "max_connections", 1);
    for (const Json::Value& item : Json::ArrayMember(value, "settings")) {
        request.settings.emplace_back(
            Json::TextMember(item, "name"), Json::TextMember(item, "value"));
    }
    const Json::Value* app = nullptr;
    if (value.HasChild("app", &app)) {
        request.app = *app;
    }
    return request;
}

void CheckCreateSite(const CreateSiteRequest& request) {
    const std::string& key = request.siteKey;
    // It's a label of the site's address as well as a key.
    if (!Tenancy::IsAllowedSiteKey(key) || key.back() == '-' || key.size() > kLongestSiteKey) {
        throw std::invalid_argument("The site key '" + key + "' can't be used: 1 to " +
            std::to_string(kLongestSiteKey) +
            " lower-case letters, digits and hyphens, not starting or ending with a hyphen");
    }
    if (std::find(kReservedSiteKeys.begin(), kReservedSiteKeys.end(), key) !=
        kReservedSiteKeys.end()) {
        throw std::invalid_argument("The site key '" + key + "' is kept for the platform");
    }
    if (StringTrim(request.displayName).empty()) {
        throw std::invalid_argument("A site needs a name");
    }
    const std::string database = DatabaseNameOf(request);
    if (database.size() > kLongestDatabaseName || (database[0] >= '0' && database[0] <= '9') ||
        database.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") !=
            std::string::npos) {
        throw std::invalid_argument("The database name '" + database + "' can't be used");
    }
    if (request.maxConnections < 1) {
        throw std::invalid_argument("A site needs at least 1 connection");
    }
    if (!request.app.Is<Json::JsonObject>()) {
        throw std::invalid_argument("The app's part of the request isn't an object");
    }
    std::string secret = FindSecret(request.app);
    for (const auto& [name, value] : request.settings) {
        if (NamesASecret(name)) secret = name;
    }
    if (!secret.empty()) {
        throw std::invalid_argument("'" + secret + "' holds a secret, and a setup job is kept "
            "and shown: set it on the site once it's there");
    }
}

std::string DatabaseNameOf(const CreateSiteRequest& request) {
    if (!request.databaseName.empty()) {
        return request.databaseName;
    }
    std::string name = "tenant_" + request.siteKey;
    std::replace(name.begin(), name.end(), '-', '_');
    return name;
}

std::string AddDomainRequest::BareDomain() const {
    return !alone && StartsWith(domain, "www.") ? domain.substr(4) : domain;
}

std::vector<std::string> AddDomainRequest::Names() const {
    if (alone) {
        return {domain};
    }
    const std::string bare = BareDomain();
    if (primary == kPrimaryBare) {
        return {bare, "www." + bare};
    }
    return {"www." + bare, bare};
}

std::string AddDomainRequest::PrimaryName() const {
    return primary == kPrimaryNeither ? std::string() : Names().front();
}

Json::Value ToJson(const AddDomainRequest& request) {
    return Json::JsonObject{{"site_key", request.siteKey}, {"domain", request.domain},
        {"dns_mode", request.dnsMode}, {"primary", request.primary}, {"alone", request.alone},
        {"has_website", request.hasWebsite}};
}

AddDomainRequest AddDomainFromJson(const Json::Value& value) {
    AddDomainRequest request;
    request.siteKey = Json::TextMember(value, "site_key");
    request.domain = Json::TextMember(value, "domain");
    request.dnsMode = Json::TextMember(value, "dns_mode", request.dnsMode);
    request.primary = Json::TextMember(value, "primary", request.primary);
    request.alone = Json::BoolMember(value, "alone");
    request.hasWebsite = Json::BoolMember(value, "has_website");
    return request;
}

void CheckAddDomain(const AddDomainRequest& request, std::string_view platformDomain) {
    if (!IsPublicName(request.BareDomain()) || !IsPublicName(request.domain)) {
        throw std::invalid_argument("'" + request.domain +
            "' isn't a domain: give it like acme.example, in lower case");
    }
    if (request.domain == platformDomain ||
        EndsWith(request.domain, "." + std::string(platformDomain))) {
        throw std::invalid_argument("'" + request.domain + "' is the platform's own");
    }
    if (request.dnsMode != DbSchema::kDnsModeExternal &&
        request.dnsMode != DbSchema::kDnsModeRoute53) {
        throw std::invalid_argument("'" + request.dnsMode + "' isn't a way to look after DNS");
    }
    if (request.primary != kPrimaryWww && request.primary != kPrimaryBare &&
        request.primary != kPrimaryNeither) {
        throw std::invalid_argument("'" + request.primary + "' isn't a choice of primary address");
    }
    if (request.alone && request.dnsMode == DbSchema::kDnsModeRoute53) {
        throw std::invalid_argument(
            "Route 53 looks after a whole domain: add the domain itself, not one name of it");
    }
}

}  // namespace SiteJobs
