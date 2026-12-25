#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "db_schema/tenant_domains.h"
#include "util/json_value.h"

namespace SiteJobs {

// What a console asks for, as `site_jobs.request` keeps it. Each Check throws
// std::invalid_argument with a sentence for the person who asked.

// A new site. Its first address is "<siteKey>.<platform domain>".
struct CreateSiteRequest {
    std::string siteKey;
    std::string displayName;
    std::string databaseName;  // empty: "tenant_" and the site key
    int64_t maxConnections = 1;
    // Written into the site's config_secrets. Only what may be shown: a job is
    // kept, so CheckCreateSite refuses a name that holds a secret.
    std::vector<std::pair<std::string, std::string>> settings;
    // Whatever the app's own create-and-seed function needs (the first
    // administrator, the time zone). An object, with nothing secret in it either.
    Json::Value app = Json::JsonObject{};
};

Json::Value ToJson(const CreateSiteRequest& request);
CreateSiteRequest CreateSiteFromJson(const Json::Value& value);
void CheckCreateSite(const CreateSiteRequest& request);
std::string DatabaseNameOf(const CreateSiteRequest& request);

// Whether a setting or a field of this name holds a secret, going by the name.
bool NamesASecret(std::string_view name);

inline constexpr std::string_view kPrimaryWww = "www";
inline constexpr std::string_view kPrimaryBare = "bare";
inline constexpr std::string_view kPrimaryNeither = "none";

// A client's own domain for a site they have.
struct AddDomainRequest {
    std::string siteKey;
    std::string domain;  // "acme.example" or "www.acme.example": both are added
    std::string dnsMode = std::string(DbSchema::kDnsModeExternal);
    std::string primary = std::string(kPrimaryWww);
    // Just this name, without its www: "book.acme.example". Then any `primary` but
    // "none" makes it the primary.
    bool alone = false;
    // A website answers there now, and must go on until DNS moves.
    bool hasWebsite = false;

    std::string BareDomain() const;
    // Every name to add, the one that matters most first.
    std::vector<std::string> Names() const;
    // The name to make the site's primary; empty for none.
    std::string PrimaryName() const;
};

Json::Value ToJson(const AddDomainRequest& request);
AddDomainRequest AddDomainFromJson(const Json::Value& value);
void CheckAddDomain(const AddDomainRequest& request, std::string_view platformDomain);

}  // namespace SiteJobs
