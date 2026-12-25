#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "business_logic/assistant/assistant_tier.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// Who is asking.
struct AssistantPerson {
    int64_t id = 0;
    Tier tier = Tier::Member;
    std::string firstName;
    std::set<std::string> permissions;  // by name
};

// The person with their tier (2.2): Admin with the admin role, Staff with any of
// `staffPermissions`, otherwise Member. std::nullopt for someone the assistant
// isn't for: an account that must change its password first, the scheduler's
// service account, the platform's support person, or none at all.
std::optional<AssistantPerson> LoadAssistantPerson(
    Transaction& transaction, int64_t personId,
    const std::vector<std::string>& staffPermissions);

// What the application knows and the platform doesn't. The application registers
// one with WebApp::SetService. Each call gets the open transaction of the
// studio's own database, and may not open another.
class AssistantContextProvider {
public:
    struct Studio {
        Transaction& transaction;
        DatabaseHelper database;
        const Secrets::SecretsHelper& secrets;
    };

    virtual ~AssistantContextProvider() = default;

    // Holding any of these makes someone Staff.
    virtual std::vector<std::string> StaffPermissions() const = 0;
    virtual std::string StudioName(const Studio& studio) = 0;
    // An IANA name, such as "America/Los_Angeles".
    virtual std::string StudioTimeZone(const Studio& studio) = 0;
    // The second system block: studio facts, words, how things work, guides and
    // the site map, for this person's permissions, and which of the site's own
    // tools to use for what: the platform's rules name none of them. Everyone with the same
    // permissions shares it (and its cache), so nothing about the person goes
    // in it.
    virtual std::string KnowledgeText(const Studio& studio, const AssistantPerson& person) = 0;
    // What stays true about the person for a conversation: membership, waiver,
    // suspension. The platform adds their first name and tier.
    virtual std::string PersonFacts(const Studio& studio, const AssistantPerson& person) = 0;

protected:
    AssistantContextProvider() = default;
    AssistantContextProvider(const AssistantContextProvider&) = delete;
    AssistantContextProvider& operator=(const AssistantContextProvider&) = delete;
};

using AssistantContextProviderPtr = std::shared_ptr<AssistantContextProvider>;

}  // namespace Assistant
