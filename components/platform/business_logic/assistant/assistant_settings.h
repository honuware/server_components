#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "business_logic/assistant/assistant_tier.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// One group's switch and limits. No value means no limit.
struct TierSettings {
    bool enabled = false;
    int64_t dailyMessages = 1;                    // per person, per studio day
    std::optional<int64_t> monthlyMessages;       // per person, per studio month
    std::optional<int64_t> groupMonthlyMessages;  // everyone in the group together
};

// What a studio's plan includes and what more costs (D7.3). The platform sets the
// first two, the studio's admins the third.
struct AllowanceSettings {
    int64_t includedMessages = 0;  // a month; 0: no allowance, only the budget
    int64_t extraPriceCentsPerThousand = 400;
    int64_t extraChargeLimitCents = 0;  // a month
};

// A studio's settings for the assistant (the assistant_* keys of
// util/secrets/secret_keys.h), read and checked.
struct AssistantSettings {
    std::array<TierSettings, kTiers.size()> tiers;
    int64_t monthlyBudgetCents = 0;
    int64_t retentionDays = 1;
    std::string displayName;
    std::string studioNotes;
    std::string houseRules;  // for staff and admins only, unlike the notes
    bool shareFlagged = true;
    std::string userProfileId;
    bool secondLook = false;  // assistant_second_look.h
    bool pickTools = false;   // assistant_tool_picker.h
    AllowanceSettings allowance;

    TierSettings& For(Tier tier) { return tiers[static_cast<std::size_t>(tier)]; }
    const TierSettings& For(Tier tier) const { return tiers[static_cast<std::size_t>(tier)]; }
};

// What is wrong with a value for one of the assistant_* keys, as a sentence for
// whoever typed it; empty when nothing is. For a page that saves them. A key
// that isn't one of them is a problem too.
//   a switch         "true" or "false"
//   the budget       0 to 100,000 cents
//   a daily limit    1 to 1,000
//   a monthly limit  empty, or 1 to 100,000
//   a group total    empty, or 1 to 1,000,000
//   retention        1 to 365 days
//   the name         1 to 40 characters
//   the notes        up to 2,000 characters
//   the house rules  up to 4,000 characters
// What the platform sets for the studio, and the extra-charge limit, which has a
// route of its own, are refused whatever the value: saving one here would skip
// what keeps a studio's bill within its limit.
std::string AssistantSettingProblem(std::string_view key, std::string_view value);

// The same for those six, for the platform and for that route.
//   the profile      empty, or up to 200 letters, digits, - and _
//   the second look  "true" or "false"
//   picking tools    "true" or "false"
//   the allowance    0 to 1,000,000 messages
//   the price        1 to 100,000 cents per 1,000
//   the charge limit 0 to 100,000 cents
std::string AssistantPlatformSettingProblem(std::string_view key, std::string_view value);

// Reads them all in one query. A stored value that fails its check reads as the
// default, and a log line names the setting (never the value: the notes are the
// studio's own words). So does a missing one, without the line.
AssistantSettings LoadAssistantSettings(
    Transaction& transaction, const Secrets::SecretsHelper& secrets);

// The allowance alone, as it is now.
AllowanceSettings LoadAllowanceSettings(
    Transaction& transaction, const Secrets::SecretsHelper& secrets);

}  // namespace Assistant
