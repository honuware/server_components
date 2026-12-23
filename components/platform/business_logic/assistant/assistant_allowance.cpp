#include "business_logic/assistant/assistant_allowance.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "util/claude/raw_json.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"

namespace Assistant {

namespace {

struct Field {
    const char* name;
    int64_t ExtraMonth::* value;
};

constexpr Field kFields[] = {
    { "messages", &ExtraMonth::messages },
    { "charge_millicents", &ExtraMonth::chargeMillicents },
    { "included_alert_80", &ExtraMonth::includedAlert80 },
    { "included_alert_100", &ExtraMonth::includedAlert100 },
    { "limit_alert_80_cents", &ExtraMonth::limitAlert80Cents },
    { "limit_alert_100_cents", &ExtraMonth::limitAlert100Cents },
};

[[noreturn]] void Unreadable() {
    throw std::runtime_error("assistant_extra_usage can't be read");
}

}  // namespace

ExtraUsage ExtraUsage::Load(Transaction& transaction, const Secrets::SecretsHelper& secrets) {
    ExtraUsage usage;
    const std::string stored = secrets.LookupSecret(transaction, Secrets::kAssistantExtraUsage);
    if (stored.empty()) {
        return usage;
    }
    if (stored.front() != '[' || !Claude::IsJson(stored)) {
        Unreadable();
    }
    const Json::Value months = Json::Value::FromText(stored);
    for (const Json::Value& json : months.GetArray()) {
        const auto number = [&](const char* name) {
            const Json::Value* found = nullptr;
            if (!json.HasChild(name, &found) || !found->Is<int64_t>()) {
                Unreadable();
            }
            return found->Get<int64_t>();
        };
        ExtraMonth month;
        for (const Field& field : kFields) {
            month.*field.value = number(field.name);
        }
        usage.months_[number("month_date_us")] = month;
    }
    return usage;
}

void ExtraUsage::Save(Transaction& transaction, Secrets::SecretsHelper& secrets) const {
    Json::JsonArray months;
    for (const auto& [monthDateUs, month] : months_) {
        Json::JsonObject json{ { "month_date_us", monthDateUs } };
        for (const Field& field : kFields) {
            json[field.name] = month.*field.value;
        }
        months.push_back(Json::Value(std::move(json)));
    }
    secrets.AddSecret(
        transaction, Secrets::kAssistantExtraUsage, Json::Value(std::move(months)).ToString());
}

ExtraMonth ExtraUsage::Get(int64_t monthDateUs) const {
    const auto found = months_.find(monthDateUs);
    return found == months_.end() ? ExtraMonth{} : found->second;
}

AllowanceUse UseOfAllowance(
    const AllowanceSettings& settings, const ExtraMonth& month, int64_t messages) {
    AllowanceUse use;
    use.includedUsed = std::max<int64_t>(messages - month.messages, 0);
    use.includedLeft = std::max<int64_t>(settings.includedMessages - use.includedUsed, 0);
    use.extraLeft = std::max<int64_t>(
        settings.extraChargeLimitCents * kMillicentsPerCent - month.chargeMillicents, 0)
        / settings.extraPriceCentsPerThousand;
    use.budgetCents = std::max(settings.includedMessages, use.includedUsed) + month.messages
        + use.extraLeft;
    return use;
}

}  // namespace Assistant
