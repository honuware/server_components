#pragma once

#include <array>
#include <string_view>

namespace Assistant {

// Who is asking. Everyone is in exactly one tier, and each tier (the studio's
// "group") has its own switch and limits.
enum class Tier { Visitor, Member, Staff, Admin };

inline constexpr std::array<Tier, 4> kTiers = {
    Tier::Visitor, Tier::Member, Tier::Staff, Tier::Admin };

// How the tables store it: DbSchema::kAssistantTier*.
std::string_view TierName(Tier tier);

}  // namespace Assistant
