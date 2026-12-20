#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "processor_kind.h"
#include "util/json_value.h"

// Phase 13.3 (VAMP parity G19): the pure half of a studio's payment settings —
// which keys each processor needs, which of them may reach a browser, the
// answer to GET /api/payment_config, the addresses the page's security headers
// must allow, and how a saved secret is shown back. The store that reads and
// writes the keys (config_secrets, encrypted) is platform's
// (business_logic/payments/processor_settings_store.h); nothing here touches
// a database.
namespace Payments {

// One box on the Payments page. Square's are the application ID, location ID
// and access token; Stripe's the publishable key, the secret (or restricted)
// key, and the webhook secret; PayPal's the client ID, client secret and
// webhook ID; Authorize.Net's the API login ID, transaction key, public client
// key and signature key.
enum class KeyField {
    SquareApplicationId,
    SquareLocationId,
    SquareAccessToken,
    StripePublishableKey,
    StripeSecretKey,
    StripeWebhookSecret,
    // Phase 26 (VAMP parity G19).
    PayPalClientId,
    PayPalClientSecret,
    PayPalWebhookId,
    AuthorizeNetApiLoginId,
    AuthorizeNetTransactionKey,
    AuthorizeNetClientKey,
    AuthorizeNetSignatureKey,
};

struct KeyFieldInfo {
    KeyField field;
    Processor processor;
    // The name in the page's JSON and in the secret's name: "access_token".
    std::string_view id;
    // The box's label: "Access token".
    std::string_view label;
    // A secret is never sent back to a browser, whoever asks; a public key is
    // (the browser's card form needs it).
    bool secret;
};

// Every key the processor needs, in the order the page shows them.
const std::vector<KeyFieldInfo>& KeyFieldsFor(Processor processor);
const KeyFieldInfo& GetKeyFieldInfo(KeyField field);
std::optional<KeyField> ParseKeyField(Processor processor, std::string_view id);

// The values entered for one processor in one mode. A key left empty is not
// set.
using ProcessorKeys = std::map<KeyField, std::string>;

// True when every key the processor needs has a value.
bool HasAllKeys(Processor processor, const ProcessorKeys& keys);

// "" when `value` looks like the right kind of key for the box, otherwise a
// sentence for the admin: a live Stripe key in the test box, a publishable key
// where the secret goes. Catches the mix-ups; the provider's own refusal
// (Test connection) catches the rest.
std::string CheckKeyShape(Mode mode, KeyField field, std::string_view value);

// The answer to the public GET /api/payment_config: the processor, the mode,
// the public keys the browser's form needs and the address of the processor's
// script. Built from the public fields only, so a secret in `keys` can never
// reach it.
Json::Value BuildPaymentConfigJson(const ProcessorMode& current, const ProcessorKeys& keys);

// The processor's browser script (Square's Web Payments SDK, Stripe.js,
// PayPal's JS SDK, Authorize.Net's AcceptUI).
std::string ScriptUrlFor(const ProcessorMode& processorMode);

// What the page's Content-Security-Policy must allow for ONE processor's card
// form. Only the current processor and mode are ever allowed, so a studio on
// Stripe does not trust Square's addresses.
struct CspSources {
    std::vector<std::string> script;
    std::vector<std::string> frame;
    std::vector<std::string> connect;
    std::vector<std::string> style;
    std::vector<std::string> font;
};

CspSources CspSourcesFor(const ProcessorMode& processorMode);

// A saved secret as the Payments page shows it: that one is set, and its last
// four characters, never more. A value too short for four characters to be
// harmless shows none.
struct MaskedKey {
    bool isSet = false;
    std::string lastFour;
};

MaskedKey MaskKey(std::string_view value);

}  // namespace Payments
