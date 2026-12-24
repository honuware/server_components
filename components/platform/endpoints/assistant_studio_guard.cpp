#include "endpoints/assistant_studio_guard.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <vector>

#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "endpoints/endpoint_auth_helper.h"
#include "util/logging.h"

namespace Endpoints {

namespace {

using namespace Assistant;

AssistantSettings SettingsOf(TransactionProvider& transactions, const Secrets::SecretsHelper& secrets) {
    std::optional<AssistantSettings> settings;
    transactions.RunInTransaction([&](Transaction& transaction) {
        settings = LoadAssistantSettings(transaction, secrets);
    });
    return settings.value();
}

bool IsOn(const AssistantSettings& settings) {
    return std::any_of(std::begin(kTiers), std::end(kTiers),
        [&](Tier tier) { return settings.For(tier).enabled; });
}

// The settings of every other site whose helpdesk is on. Throws when one can't be
// read.
std::vector<AssistantSettings> OthersOn(EndpointAuthHelper& helper) {
    const auto resolver = helper.App().GetTenantResolver();
    if (!resolver) return {};  // a server for one site
    const auto sites = resolver->ListActive();
    if (!sites) throw std::runtime_error("the resolver can't list its sites");
    std::vector<AssistantSettings> on;
    for (const Tenancy::TenantContext& site : *sites) {
        if (site.siteKey == helper.GetTenantContext().siteKey) continue;
        const auto registry = helper.App().GetTenantResourceRegistry();
        const Tenancy::TenantResourcesPtr resources = registry ? registry->GetOrCreate(site) : nullptr;
        // The server's own secrets, which a site without any falls back to, are
        // another studio's.
        if (!resources || !resources->transactionProvider || !resources->secretsHelper) {
            throw std::runtime_error("no way to read site " + site.siteKey);
        }
        AssistantSettings settings =
            SettingsOf(*resources->transactionProvider, *resources->secretsHelper);
        if (IsOn(settings)) on.push_back(std::move(settings));
    }
    return on;
}

}  // namespace

std::string SecondStudioProblem(EndpointAuthHelper& helper) {
    std::vector<AssistantSettings> on;
    try {
        on = OthersOn(helper);
    } catch (const std::exception& e) {
        LogError() << "[assistant] event=studio_guard_failed error=\"" << e.what() << "\"\n";
        return "The helpdesk can't be turned on right now. Try again later.";
    }
    if (on.empty()) return "";
    on.push_back(SettingsOf(*helper.GetTransactionProvider(), *helper.GetSecretsHelper()));
    const bool ready = std::all_of(on.begin(), on.end(),
        [](const AssistantSettings& settings) { return !settings.userProfileId.empty(); });
    return ready ? ""
                 : "The platform team has to finish setting up the helpdesk before your studio "
                   "can turn it on. Ask them to add its user profile.";
}

}  // namespace Endpoints
