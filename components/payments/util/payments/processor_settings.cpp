#include "processor_settings.h"

namespace Payments {

namespace {

const std::vector<KeyFieldInfo>& AllFields() {
    static const std::vector<KeyFieldInfo> fields = {
        {KeyField::SquareApplicationId, Processor::Square, "application_id", "Application ID", false},
        {KeyField::SquareLocationId, Processor::Square, "location_id", "Location ID", false},
        {KeyField::SquareAccessToken, Processor::Square, "access_token", "Access token", true},
        {KeyField::StripePublishableKey, Processor::Stripe, "publishable_key", "Publishable key", false},
        {KeyField::StripeSecretKey, Processor::Stripe, "secret_key", "Secret or restricted key", true},
        {KeyField::StripeWebhookSecret, Processor::Stripe, "webhook_secret", "Webhook secret", true},
    };
    return fields;
}

bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

// A secret this short is mostly its own last four characters.
constexpr size_t kShortestMaskableSecret = 12;
constexpr size_t kMaskShownCharacters = 4;

}  // namespace

const std::vector<KeyFieldInfo>& KeyFieldsFor(Processor processor) {
    static const std::map<Processor, std::vector<KeyFieldInfo>> byProcessor = [] {
        std::map<Processor, std::vector<KeyFieldInfo>> grouped;
        for (const KeyFieldInfo& info : AllFields()) {
            grouped[info.processor].push_back(info);
        }
        return grouped;
    }();
    return byProcessor.at(processor);
}

const KeyFieldInfo& GetKeyFieldInfo(KeyField field) {
    for (const KeyFieldInfo& info : AllFields()) {
        if (info.field == field) return info;
    }
    return AllFields().front();
}

std::optional<KeyField> ParseKeyField(Processor processor, std::string_view id) {
    for (const KeyFieldInfo& info : KeyFieldsFor(processor)) {
        if (info.id == id) return info.field;
    }
    return std::nullopt;
}

bool HasAllKeys(Processor processor, const ProcessorKeys& keys) {
    for (const KeyFieldInfo& info : KeyFieldsFor(processor)) {
        auto found = keys.find(info.field);
        if (found == keys.end() || found->second.empty()) return false;
    }
    return true;
}

std::string CheckKeyShape(Mode mode, KeyField field, std::string_view value) {
    const std::string wanted(ModeName(mode));
    const std::string other(ModeName(mode == Mode::Test ? Mode::Live : Mode::Test));
    switch (field) {
        case KeyField::StripePublishableKey: {
            if (StartsWith(value, "sk_") || StartsWith(value, "rk_")) {
                return "That is a secret key. The publishable key starts with pk_.";
            }
            if (!StartsWith(value, "pk_")) {
                return "A Stripe publishable key starts with pk_.";
            }
            if (StartsWith(value, "pk_" + other + "_")) {
                return "That is a " + other + " key, and this box is for " + wanted + " keys.";
            }
            return "";
        }
        case KeyField::StripeSecretKey: {
            if (StartsWith(value, "pk_")) {
                return "That is the publishable key. The secret key starts with sk_, "
                       "and a restricted key with rk_.";
            }
            if (!StartsWith(value, "sk_") && !StartsWith(value, "rk_")) {
                return "A Stripe secret key starts with sk_, and a restricted key with rk_.";
            }
            if (StartsWith(value, "sk_" + other + "_") || StartsWith(value, "rk_" + other + "_")) {
                return "That is a " + other + " key, and this box is for " + wanted + " keys.";
            }
            return "";
        }
        case KeyField::StripeWebhookSecret:
            return StartsWith(value, "whsec_") ? "" : "A Stripe webhook secret starts with whsec_.";
        case KeyField::SquareApplicationId:
        case KeyField::SquareLocationId:
        case KeyField::SquareAccessToken:
            // Square's sandbox and production credentials look alike; its own
            // answer to Test connection is what tells them apart.
            return value.empty() ? "This box can't be empty." : "";
    }
    return "";
}

std::string ScriptUrlFor(const ProcessorMode& processorMode) {
    if (processorMode.processor == Processor::Stripe) {
        return "https://js.stripe.com/v3/";
    }
    return processorMode.mode == Mode::Test
        ? "https://sandbox.web.squarecdn.com/v1/square.js"
        : "https://web.squarecdn.com/v1/square.js";
}

Json::Value BuildPaymentConfigJson(const ProcessorMode& current, const ProcessorKeys& keys) {
    Json::JsonObject config{
        {"processor", Json::Value(std::string(ProcessorName(current.processor)))},
        {"mode", Json::Value(std::string(ModeName(current.mode)))},
        {"script_url", Json::Value(ScriptUrlFor(current))},
    };
    // Only fields marked public are ever copied across: a new secret field
    // can't leak by being added to the table and forgotten here.
    for (const KeyFieldInfo& info : KeyFieldsFor(current.processor)) {
        if (info.secret) continue;
        auto found = keys.find(info.field);
        config[std::string(info.id)] =
            Json::Value(found == keys.end() ? std::string() : found->second);
    }
    return Json::Value(std::move(config));
}

CspSources CspSourcesFor(const ProcessorMode& processorMode) {
    CspSources sources;
    if (processorMode.processor == Processor::Stripe) {
        sources.script = {"https://js.stripe.com"};
        sources.frame = {"https://js.stripe.com", "https://hooks.stripe.com"};
        sources.connect = {"https://api.stripe.com"};
        return sources;
    }
    // Square's card form also loads its fonts from these two addresses.
    sources.font = {"https://square-fonts-production-f.squarecdn.com",
                    "https://d1g145x70srn7h.cloudfront.net"};
    if (processorMode.mode == Mode::Test) {
        sources.script = {"https://sandbox.web.squarecdn.com"};
        sources.frame = {
            "https://sandbox.web.squarecdn.com", "https://pci-connect.squareupsandbox.com"};
        sources.connect = {
            "https://pci-connect.squareupsandbox.com", "https://connect.squareupsandbox.com"};
        sources.style = {"https://sandbox.web.squarecdn.com"};
        return sources;
    }
    sources.script = {"https://web.squarecdn.com"};
    sources.frame = {"https://web.squarecdn.com", "https://pci-connect.squareup.com"};
    sources.connect = {"https://pci-connect.squareup.com", "https://connect.squareup.com"};
    sources.style = {"https://web.squarecdn.com"};
    return sources;
}

MaskedKey MaskKey(std::string_view value) {
    MaskedKey masked;
    masked.isSet = !value.empty();
    if (value.size() >= kShortestMaskableSecret) {
        masked.lastFour = std::string(value.substr(value.size() - kMaskShownCharacters));
    }
    return masked;
}

}  // namespace Payments
