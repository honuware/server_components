#include "business_logic/assistant/assistant_tier.h"

#include "db_schema/assistant_tables.h"

namespace Assistant {

std::string_view TierName(Tier tier) {
    switch (tier) {
        case Tier::Visitor: return DbSchema::kAssistantTierVisitor;
        case Tier::Member: return DbSchema::kAssistantTierMember;
        case Tier::Staff: return DbSchema::kAssistantTierStaff;
        case Tier::Admin: return DbSchema::kAssistantTierAdmin;
    }
    return DbSchema::kAssistantTierVisitor;  // the one that may do least
}

}  // namespace Assistant
