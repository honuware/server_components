#include "business_logic/assistant/assistant_settings.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <vector>

#include "util/logging.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secret_values.h"
#include "util/types.h"

namespace Assistant {

namespace {

enum class Kind { Switch, Number, OptionalNumber, Text };

// For a Text, min and max are its length in characters.
struct Rule {
    std::string_view key;
    Kind kind;
    int64_t min = 0;
    int64_t max = 0;
};

struct TierKeys {
    Tier tier;
    std::string_view enabled;
    std::string_view daily;
    std::string_view monthly;
    std::string_view group;
};

constexpr TierKeys kTierKeys[] = {
    { Tier::Visitor, Secrets::kAssistantEnabledForVisitors, Secrets::kAssistantDailyMessagesVisitor,
      Secrets::kAssistantMonthlyMessagesVisitor, Secrets::kAssistantGroupMonthlyMessagesVisitor },
    { Tier::Member, Secrets::kAssistantEnabledForMembers, Secrets::kAssistantDailyMessagesMember,
      Secrets::kAssistantMonthlyMessagesMember, Secrets::kAssistantGroupMonthlyMessagesMember },
    { Tier::Staff, Secrets::kAssistantEnabledForStaff, Secrets::kAssistantDailyMessagesStaff,
      Secrets::kAssistantMonthlyMessagesStaff, Secrets::kAssistantGroupMonthlyMessagesStaff },
    { Tier::Admin, Secrets::kAssistantEnabledForAdmins, Secrets::kAssistantDailyMessagesAdmin,
      Secrets::kAssistantMonthlyMessagesAdmin, Secrets::kAssistantGroupMonthlyMessagesAdmin },
};

const std::vector<Rule>& Rules() {
    static const std::vector<Rule> rules = [] {
        std::vector<Rule> all = {
            { Secrets::kAssistantMonthlyBudgetCents, Kind::Number, 0, 100'000 },
            { Secrets::kAssistantRetentionDays, Kind::Number, 1, 365 },
            { Secrets::kAssistantDisplayName, Kind::Text, 1, 40 },
            { Secrets::kAssistantStudioNotes, Kind::Text, 0, 2'000 },
            { Secrets::kAssistantShareFlagged, Kind::Switch },
        };
        for (const TierKeys& keys : kTierKeys) {
            all.push_back({ keys.enabled, Kind::Switch });
            all.push_back({ keys.daily, Kind::Number, 1, 1'000 });
            all.push_back({ keys.monthly, Kind::OptionalNumber, 1, 100'000 });
            all.push_back({ keys.group, Kind::OptionalNumber, 1, 1'000'000 });
        }
        return all;
    }();
    return rules;
}

// The whole of `value` as a number; nullopt for anything else, a space or a
// plus sign included.
std::optional<int64_t> ParseNumber(std::string_view value) {
    int64_t number = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
    if (error != std::errc() || end != value.data() + value.size()) {
        return std::nullopt;
    }
    return number;
}

// UTF-8 characters, not bytes: every byte but a continuation byte starts one.
int64_t CountCharacters(std::string_view text) {
    return std::count_if(text.begin(), text.end(), [](char byte) {
        return (static_cast<unsigned char>(byte) & 0xC0) != 0x80;
    });
}

// 100000 as "100,000".
std::string WithCommas(int64_t number) {
    std::string digits = std::to_string(number);
    for (int64_t at = static_cast<int64_t>(digits.size()) - 3; at > 0; at -= 3) {
        digits.insert(static_cast<std::size_t>(at), ",");
    }
    return digits;
}

std::string Problem(const Rule& rule, std::string_view value) {
    const std::string range = WithCommas(rule.min) + " to " + WithCommas(rule.max);
    switch (rule.kind) {
        case Kind::Switch:
            return value == "true" || value == "false" ? "" : "Must be true or false";
        case Kind::OptionalNumber:
            if (value.empty()) {
                return "";
            }
            [[fallthrough]];
        case Kind::Number: {
            const std::optional<int64_t> number = ParseNumber(value);
            if (number && *number >= rule.min && *number <= rule.max) {
                return "";
            }
            return "Must be a whole number from " + range
                + (rule.kind == Kind::OptionalNumber ? ", or empty for no limit" : "");
        }
        case Kind::Text: {
            const int64_t length = CountCharacters(value);
            if (length < rule.min) {
                return "Can't be empty";
            }
            return length <= rule.max ? "" : "Can't be longer than " + WithCommas(rule.max) + " characters";
        }
    }
    return "Unknown setting";
}

}  // namespace

std::string AssistantSettingProblem(std::string_view key, std::string_view value) {
    for (const Rule& rule : Rules()) {
        if (rule.key == key) {
            return Problem(rule, value);
        }
    }
    return "Unknown setting";
}

AssistantSettings LoadAssistantSettings(
    Transaction& transaction, const Secrets::SecretsHelper& secrets) {
    std::map<std::string, std::string, std::less<>> defaults;
    Secrets::Values::FillInAssistantSecrets([&](std::string_view key, std::string_view value) {
        defaults.emplace(key, value);
    });

    std::vector<std::string_view> names;
    for (const Rule& rule : Rules()) {
        names.push_back(rule.key);
    }
    // Only the stored ones: an empty value can be the studio's "no limit", which
    // a missing row isn't.
    KeyValueTable values = secrets.LookupStoredSecrets(transaction, names);
    for (const Rule& rule : Rules()) {
        const std::string key(rule.key);
        const auto stored = values.find(key);
        if (stored != values.end()) {
            if (Problem(rule, stored->second).empty()) {
                continue;
            }
            LogWarning() << "Setting " << rule.key
                         << " holds a value it may not; using its default" << std::endl;
        }
        values[key] = defaults.at(key);
    }

    // Every value has passed its check by now, the defaults' included
    // (assistant_settings_test checks those).
    const auto text = [&](std::string_view key) { return values.at(std::string(key)); };
    const auto isOn = [&](std::string_view key) { return text(key) == "true"; };
    const auto number = [&](std::string_view key) { return ParseNumber(text(key)); };

    AssistantSettings settings;
    for (const TierKeys& keys : kTierKeys) {
        TierSettings& tier = settings.For(keys.tier);
        tier.enabled = isOn(keys.enabled);
        tier.dailyMessages = number(keys.daily).value();
        tier.monthlyMessages = number(keys.monthly);
        tier.groupMonthlyMessages = number(keys.group);
    }
    settings.monthlyBudgetCents = number(Secrets::kAssistantMonthlyBudgetCents).value();
    settings.retentionDays = number(Secrets::kAssistantRetentionDays).value();
    settings.displayName = text(Secrets::kAssistantDisplayName);
    settings.studioNotes = text(Secrets::kAssistantStudioNotes);
    settings.shareFlagged = isOn(Secrets::kAssistantShareFlagged);
    return settings;
}

}  // namespace Assistant
