#include "processor_settings.h"

#include <cctype>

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
        // PayPal's client ID is public (the browser's SDK needs it); the webhook
        // ID names which of the studio's webhooks to verify against, which the
        // browser never needs, so it is kept like a secret.
        {KeyField::PayPalClientId, Processor::PayPal, "client_id", "Client ID", false},
        {KeyField::PayPalClientSecret, Processor::PayPal, "client_secret", "Client secret", true},
        {KeyField::PayPalWebhookId, Processor::PayPal, "webhook_id", "Webhook ID", true},
        // AcceptUI wants the API login ID and the public client key in the
        // page; the transaction key and signature key stay on the server.
        {KeyField::AuthorizeNetApiLoginId, Processor::AuthorizeNet, "api_login_id", "API login ID", false},
        {KeyField::AuthorizeNetTransactionKey, Processor::AuthorizeNet, "transaction_key", "Transaction key", true},
        {KeyField::AuthorizeNetClientKey, Processor::AuthorizeNet, "client_key", "Public client key", false},
        {KeyField::AuthorizeNetSignatureKey, Processor::AuthorizeNet, "signature_key", "Signature key", true},
    };
    return fields;
}

bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

// A key is one run of characters: a space or a line break inside one is a
// paste that took too much.
bool IsOneToken(std::string_view value) {
    if (value.empty()) return false;
    for (unsigned char character : value) {
        if (std::isspace(character)) return false;
    }
    return true;
}

bool IsHex(std::string_view value) {
    if (value.empty()) return false;
    for (unsigned char character : value) {
        if (!std::isxdigit(character)) return false;
    }
    return true;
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
        case KeyField::PayPalClientId:
        case KeyField::PayPalClientSecret:
        case KeyField::PayPalWebhookId:
        case KeyField::AuthorizeNetApiLoginId:
        case KeyField::AuthorizeNetTransactionKey:
        case KeyField::AuthorizeNetClientKey:
            // PayPal's sandbox and live credentials, and Authorize.Net's, look
            // alike; the provider's own answer to Test connection tells them
            // apart. Here only a paste that took too much is caught.
            if (value.empty()) return "This box can't be empty.";
            return IsOneToken(value) ? "" : "This key has a space or a line break in it.";
        case KeyField::AuthorizeNetSignatureKey:
            if (value.empty()) return "This box can't be empty.";
            return IsHex(value) ? ""
                                : "An Authorize.Net signature key is made of the digits 0-9 and the letters A-F.";
    }
    return "";
}

std::string ScriptUrlFor(const ProcessorMode& processorMode) {
    if (processorMode.processor == Processor::Stripe) {
        return "https://js.stripe.com/v3/";
    }
    if (processorMode.processor == Processor::PayPal) {
        // One address for both: the client ID in the page's query decides
        // whether the SDK talks to the sandbox or to live.
        return "https://www.paypal.com/sdk/js";
    }
    if (processorMode.processor == Processor::AuthorizeNet) {
        return processorMode.mode == Mode::Test
            ? "https://jstest.authorize.net/v3/AcceptUI.js"
            : "https://js.authorize.net/v3/AcceptUI.js";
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
    if (processorMode.processor == Processor::PayPal) {
        // PayPal's SDK, its Card Fields frames and its 3-D Secure check
        // (Cardinal) are all on these. The wildcard covers www.paypal.com and
        // www.sandbox.paypal.com, so the sandbox needs no address of its own.
        sources.script = {"https://*.paypal.com", "https://*.paypalobjects.com"};
        sources.frame = {"https://*.paypal.com", "https://*.cardinalcommerce.com"};
        sources.connect = {"https://*.paypal.com", "https://*.cardinalcommerce.com"};
        return sources;
    }
    if (processorMode.processor == Processor::AuthorizeNet) {
        // AcceptUI's script and the hosted form's frame, and the calls the
        // frame's own page makes. The sandbox and live addresses are kept apart.
        if (processorMode.mode == Mode::Test) {
            sources.script = {"https://jstest.authorize.net"};
            sources.frame = {"https://test.authorize.net", "https://jstest.authorize.net"};
            sources.connect = {"https://apitest.authorize.net", "https://test.authorize.net"};
            return sources;
        }
        sources.script = {"https://js.authorize.net"};
        sources.frame = {"https://accept.authorize.net", "https://js.authorize.net"};
        sources.connect = {"https://api.authorize.net", "https://accept.authorize.net"};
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
