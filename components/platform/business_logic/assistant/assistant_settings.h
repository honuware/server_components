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

// A studio's settings for the assistant (the assistant_* keys of
// util/secrets/secret_keys.h), read and checked.
struct AssistantSettings {
    std::array<TierSettings, kTiers.size()> tiers;
    int64_t monthlyBudgetCents = 0;
    int64_t retentionDays = 1;
    std::string displayName;
    std::string studioNotes;
    bool shareFlagged = true;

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
std::string AssistantSettingProblem(std::string_view key, std::string_view value);

// Reads them all in one query. A stored value that fails its check reads as the
// default, and a log line names the setting (never the value: the notes are the
// studio's own words). So does a missing one, without the line.
AssistantSettings LoadAssistantSettings(
    Transaction& transaction, const Secrets::SecretsHelper& secrets);

}  // namespace Assistant
