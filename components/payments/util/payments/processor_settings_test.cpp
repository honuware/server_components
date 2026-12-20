#include "processor_settings.h"

#include <gtest/gtest.h>

namespace Payments {
namespace {

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

ProcessorKeys StripeKeys() {
    return {
        {KeyField::StripePublishableKey, "pk_test_PUBLISHABLE123"},
        {KeyField::StripeSecretKey, "sk_test_SECRETSECRET999"},
        {KeyField::StripeWebhookSecret, "whsec_WEBHOOKSECRET555"},
    };
}

ProcessorKeys SquareKeys() {
    return {
        {KeyField::SquareApplicationId, "sandbox-sq0idb-APPID"},
        {KeyField::SquareLocationId, "LOCATION1"},
        {KeyField::SquareAccessToken, "EAAAACCESSTOKENVALUE"},
    };
}

ProcessorKeys PayPalKeys() {
    return {
        {KeyField::PayPalClientId, "AYPAYPALCLIENTIDVALUE"},
        {KeyField::PayPalClientSecret, "EPAYPALCLIENTSECRETVALUE"},
        {KeyField::PayPalWebhookId, "WEBHOOKIDVALUE12345"},
    };
}

ProcessorKeys AuthorizeNetKeys() {
    return {
        {KeyField::AuthorizeNetApiLoginId, "LOGINID5Kx"},
        {KeyField::AuthorizeNetTransactionKey, "TRANSACTIONKEY9988"},
        {KeyField::AuthorizeNetClientKey, "PUBLICCLIENTKEYVALUE"},
        {KeyField::AuthorizeNetSignatureKey, "ABCDEF0123456789ABCDEF0123456789"},
    };
}

TEST(ProcessorSettingsTest, EachProcessorListsItsOwnKeysInOrder) {
    const auto& square = KeyFieldsFor(Processor::Square);
    ASSERT_EQ(square.size(), 3u);
    EXPECT_EQ(square[0].id, "application_id");
    EXPECT_EQ(square[1].id, "location_id");
    EXPECT_EQ(square[2].id, "access_token");

    const auto& stripe = KeyFieldsFor(Processor::Stripe);
    ASSERT_EQ(stripe.size(), 3u);
    EXPECT_EQ(stripe[0].id, "publishable_key");
    EXPECT_EQ(stripe[1].id, "secret_key");
    EXPECT_EQ(stripe[2].id, "webhook_secret");
}

TEST(ProcessorSettingsTest, OnlyTheTokensAndSecretsAreSecret) {
    EXPECT_FALSE(GetKeyFieldInfo(KeyField::SquareApplicationId).secret);
    EXPECT_FALSE(GetKeyFieldInfo(KeyField::SquareLocationId).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::SquareAccessToken).secret);
    EXPECT_FALSE(GetKeyFieldInfo(KeyField::StripePublishableKey).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::StripeSecretKey).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::StripeWebhookSecret).secret);
}

TEST(ProcessorSettingsTest, ParseKeyFieldKnowsOnlyTheProcessorsOwnNames) {
    EXPECT_EQ(ParseKeyField(Processor::Stripe, "secret_key"), KeyField::StripeSecretKey);
    EXPECT_EQ(ParseKeyField(Processor::Square, "access_token"), KeyField::SquareAccessToken);
    EXPECT_FALSE(ParseKeyField(Processor::Square, "secret_key").has_value());
    EXPECT_FALSE(ParseKeyField(Processor::Stripe, "").has_value());
}

TEST(ProcessorSettingsTest, HasAllKeysNeedsEveryOneNonEmpty) {
    ProcessorKeys keys = StripeKeys();
    EXPECT_TRUE(HasAllKeys(Processor::Stripe, keys));
    EXPECT_FALSE(HasAllKeys(Processor::Square, keys));
    keys[KeyField::StripeWebhookSecret] = "";
    EXPECT_FALSE(HasAllKeys(Processor::Stripe, keys));
    keys.erase(KeyField::StripeWebhookSecret);
    EXPECT_FALSE(HasAllKeys(Processor::Stripe, keys));
}

TEST(ProcessorSettingsTest, PaymentConfigNeverCarriesASecret) {
    for (const ProcessorMode& current : {
             ProcessorMode{Processor::Stripe, Mode::Test}, ProcessorMode{Processor::Stripe, Mode::Live},
             ProcessorMode{Processor::Square, Mode::Test}, ProcessorMode{Processor::Square, Mode::Live}}) {
        ProcessorKeys keys = StripeKeys();
        for (const auto& [field, value] : SquareKeys()) keys[field] = value;
        const std::string body = BuildPaymentConfigJson(current, keys).ToString();
        EXPECT_FALSE(Contains(body, "SECRETSECRET999")) << body;
        EXPECT_FALSE(Contains(body, "WEBHOOKSECRET555")) << body;
        EXPECT_FALSE(Contains(body, "EAAAACCESSTOKENVALUE")) << body;
        EXPECT_FALSE(Contains(body, "secret")) << body;
        EXPECT_FALSE(Contains(body, "access_token")) << body;
    }
}

TEST(ProcessorSettingsTest, StripeConfigHasThePublishableKeyAndScript) {
    Json::Value config = BuildPaymentConfigJson({Processor::Stripe, Mode::Test}, StripeKeys());
    EXPECT_EQ(config["processor"].Get<std::string>(), "stripe");
    EXPECT_EQ(config["mode"].Get<std::string>(), "test");
    EXPECT_EQ(config["publishable_key"].Get<std::string>(), "pk_test_PUBLISHABLE123");
    EXPECT_EQ(config["script_url"].Get<std::string>(), "https://js.stripe.com/v3/");
    EXPECT_FALSE(Contains(config.ToString(), "application_id"));
}

TEST(ProcessorSettingsTest, SquareConfigHasTheIdsAndTheModesScript) {
    Json::Value test = BuildPaymentConfigJson({Processor::Square, Mode::Test}, SquareKeys());
    EXPECT_EQ(test["application_id"].Get<std::string>(), "sandbox-sq0idb-APPID");
    EXPECT_EQ(test["location_id"].Get<std::string>(), "LOCATION1");
    EXPECT_EQ(test["script_url"].Get<std::string>(), "https://sandbox.web.squarecdn.com/v1/square.js");

    Json::Value live = BuildPaymentConfigJson({Processor::Square, Mode::Live}, SquareKeys());
    EXPECT_EQ(live["script_url"].Get<std::string>(), "https://web.squarecdn.com/v1/square.js");
}

TEST(ProcessorSettingsTest, ConfigWithNoKeysYetAnswersEmptyIds) {
    Json::Value config = BuildPaymentConfigJson({Processor::Square, Mode::Test}, {});
    EXPECT_EQ(config["application_id"].Get<std::string>(), "");
    EXPECT_EQ(config["location_id"].Get<std::string>(), "");
}

TEST(ProcessorSettingsTest, CspAllowsOnlyTheCurrentProcessorsAddresses) {
    CspSources stripe = CspSourcesFor({Processor::Stripe, Mode::Live});
    EXPECT_EQ(stripe.script, std::vector<std::string>({"https://js.stripe.com"}));
    EXPECT_EQ(stripe.frame.size(), 2u);
    for (const auto* list : {&stripe.script, &stripe.frame, &stripe.connect, &stripe.style, &stripe.font}) {
        for (const std::string& address : *list) EXPECT_FALSE(Contains(address, "square")) << address;
    }

    CspSources square = CspSourcesFor({Processor::Square, Mode::Live});
    for (const auto* list : {&square.script, &square.frame, &square.connect, &square.style, &square.font}) {
        for (const std::string& address : *list) EXPECT_FALSE(Contains(address, "stripe")) << address;
    }
}

TEST(ProcessorSettingsTest, SquareLiveDoesNotTrustTheSandbox) {
    CspSources live = CspSourcesFor({Processor::Square, Mode::Live});
    CspSources test = CspSourcesFor({Processor::Square, Mode::Test});
    for (const auto* list : {&live.script, &live.frame, &live.connect, &live.style}) {
        for (const std::string& address : *list) EXPECT_FALSE(Contains(address, "sandbox")) << address;
    }
    ASSERT_FALSE(test.script.empty());
    EXPECT_TRUE(Contains(test.script[0], "sandbox"));
}

TEST(ProcessorSettingsTest, MaskShowsOnlyTheLastFourOfALongSecret) {
    MaskedKey masked = MaskKey("sk_test_SECRETSECRET9999");
    EXPECT_TRUE(masked.isSet);
    EXPECT_EQ(masked.lastFour, "9999");
}

TEST(ProcessorSettingsTest, MaskShowsNothingOfAShortOrEmptyValue) {
    EXPECT_FALSE(MaskKey("").isSet);
    EXPECT_EQ(MaskKey("").lastFour, "");
    MaskedKey shortValue = MaskKey("abcd1234");
    EXPECT_TRUE(shortValue.isSet);
    EXPECT_EQ(shortValue.lastFour, "");
}

TEST(ProcessorSettingsTest, KeyShapeCatchesALiveKeyInTheTestBox) {
    EXPECT_EQ(CheckKeyShape(Mode::Test, KeyField::StripeSecretKey, "sk_test_abc"), "");
    EXPECT_EQ(CheckKeyShape(Mode::Test, KeyField::StripeSecretKey, "rk_test_abc"), "");
    EXPECT_EQ(CheckKeyShape(Mode::Live, KeyField::StripeSecretKey, "sk_live_abc"), "");
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Test, KeyField::StripeSecretKey, "sk_live_abc"), "live key"));
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Live, KeyField::StripePublishableKey, "pk_test_abc"), "test key"));
}

TEST(ProcessorSettingsTest, KeyShapeCatchesKeysInTheWrongBox) {
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Test, KeyField::StripeSecretKey, "pk_test_abc"), "publishable"));
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Test, KeyField::StripePublishableKey, "sk_test_abc"), "secret key"));
    EXPECT_FALSE(CheckKeyShape(Mode::Test, KeyField::StripeSecretKey, "nonsense").empty());
    EXPECT_FALSE(CheckKeyShape(Mode::Test, KeyField::StripeWebhookSecret, "sk_test_abc").empty());
    EXPECT_EQ(CheckKeyShape(Mode::Test, KeyField::StripeWebhookSecret, "whsec_abc"), "");
    EXPECT_FALSE(CheckKeyShape(Mode::Test, KeyField::SquareAccessToken, "").empty());
    EXPECT_EQ(CheckKeyShape(Mode::Live, KeyField::SquareAccessToken, "EAAAx"), "");
}

// ---- Phase 26: PayPal and Authorize.Net ----------------------------------

TEST(ProcessorSettingsTest, PayPalAndAuthorizeNetListTheKeysThePlanNames) {
    const auto& paypal = KeyFieldsFor(Processor::PayPal);
    ASSERT_EQ(paypal.size(), 3u);
    EXPECT_EQ(paypal[0].id, "client_id");
    EXPECT_EQ(paypal[1].id, "client_secret");
    EXPECT_EQ(paypal[2].id, "webhook_id");

    const auto& authorizeNet = KeyFieldsFor(Processor::AuthorizeNet);
    ASSERT_EQ(authorizeNet.size(), 4u);
    EXPECT_EQ(authorizeNet[0].id, "api_login_id");
    EXPECT_EQ(authorizeNet[1].id, "transaction_key");
    EXPECT_EQ(authorizeNet[2].id, "client_key");
    EXPECT_EQ(authorizeNet[3].id, "signature_key");
}

TEST(ProcessorSettingsTest, OnlyTheBrowsersKeysArePublicOnPayPalAndAuthorizeNet) {
    EXPECT_FALSE(GetKeyFieldInfo(KeyField::PayPalClientId).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::PayPalClientSecret).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::PayPalWebhookId).secret);
    EXPECT_FALSE(GetKeyFieldInfo(KeyField::AuthorizeNetApiLoginId).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::AuthorizeNetTransactionKey).secret);
    EXPECT_FALSE(GetKeyFieldInfo(KeyField::AuthorizeNetClientKey).secret);
    EXPECT_TRUE(GetKeyFieldInfo(KeyField::AuthorizeNetSignatureKey).secret);
}

TEST(ProcessorSettingsTest, AStudioMissingAKeyHasNotGotAllOfThatProcessorsKeys) {
    for (KeyField field : {KeyField::PayPalClientId, KeyField::PayPalClientSecret, KeyField::PayPalWebhookId}) {
        ProcessorKeys keys = PayPalKeys();
        EXPECT_TRUE(HasAllKeys(Processor::PayPal, keys));
        keys.erase(field);
        EXPECT_FALSE(HasAllKeys(Processor::PayPal, keys));
        keys[field] = "";
        EXPECT_FALSE(HasAllKeys(Processor::PayPal, keys));
    }
    for (KeyField field : {KeyField::AuthorizeNetApiLoginId, KeyField::AuthorizeNetTransactionKey,
                           KeyField::AuthorizeNetClientKey, KeyField::AuthorizeNetSignatureKey}) {
        ProcessorKeys keys = AuthorizeNetKeys();
        EXPECT_TRUE(HasAllKeys(Processor::AuthorizeNet, keys));
        keys.erase(field);
        EXPECT_FALSE(HasAllKeys(Processor::AuthorizeNet, keys));
    }
    // One processor's keys never satisfy another's.
    EXPECT_FALSE(HasAllKeys(Processor::PayPal, AuthorizeNetKeys()));
    EXPECT_FALSE(HasAllKeys(Processor::AuthorizeNet, PayPalKeys()));
}

TEST(ProcessorSettingsTest, ParseKeyFieldForPayPalAndAuthorizeNet) {
    EXPECT_EQ(ParseKeyField(Processor::PayPal, "client_secret"), KeyField::PayPalClientSecret);
    EXPECT_EQ(ParseKeyField(Processor::AuthorizeNet, "signature_key"), KeyField::AuthorizeNetSignatureKey);
    EXPECT_FALSE(ParseKeyField(Processor::PayPal, "signature_key").has_value());
    EXPECT_FALSE(ParseKeyField(Processor::AuthorizeNet, "client_secret").has_value());
}

TEST(ProcessorSettingsTest, PayPalConfigHasTheClientIdAndNoSecret) {
    for (Mode mode : {Mode::Test, Mode::Live}) {
        Json::Value config = BuildPaymentConfigJson({Processor::PayPal, mode}, PayPalKeys());
        EXPECT_EQ(config["processor"].Get<std::string>(), "paypal");
        EXPECT_EQ(config["client_id"].Get<std::string>(), "AYPAYPALCLIENTIDVALUE");
        EXPECT_EQ(config["script_url"].Get<std::string>(), "https://www.paypal.com/sdk/js");
        const std::string body = config.ToString();
        EXPECT_FALSE(Contains(body, "PAYPALCLIENTSECRETVALUE")) << body;
        EXPECT_FALSE(Contains(body, "WEBHOOKIDVALUE12345")) << body;
        EXPECT_FALSE(Contains(body, "client_secret")) << body;
        EXPECT_FALSE(Contains(body, "webhook_id")) << body;
    }
}

TEST(ProcessorSettingsTest, AuthorizeNetConfigHasItsPublicKeysAndTheModesScript) {
    Json::Value test = BuildPaymentConfigJson({Processor::AuthorizeNet, Mode::Test}, AuthorizeNetKeys());
    EXPECT_EQ(test["api_login_id"].Get<std::string>(), "LOGINID5Kx");
    EXPECT_EQ(test["client_key"].Get<std::string>(), "PUBLICCLIENTKEYVALUE");
    EXPECT_EQ(test["script_url"].Get<std::string>(), "https://jstest.authorize.net/v3/AcceptUI.js");

    Json::Value live = BuildPaymentConfigJson({Processor::AuthorizeNet, Mode::Live}, AuthorizeNetKeys());
    EXPECT_EQ(live["script_url"].Get<std::string>(), "https://js.authorize.net/v3/AcceptUI.js");

    for (const Json::Value* config : {&test, &live}) {
        const std::string body = config->ToString();
        EXPECT_FALSE(Contains(body, "TRANSACTIONKEY9988")) << body;
        EXPECT_FALSE(Contains(body, "ABCDEF0123456789")) << body;
        EXPECT_FALSE(Contains(body, "transaction_key")) << body;
        EXPECT_FALSE(Contains(body, "signature_key")) << body;
    }
}

TEST(ProcessorSettingsTest, EveryProcessorsConfigIsFreeOfEveryOthersSecrets) {
    ProcessorKeys everything = StripeKeys();
    for (const auto& keys : {SquareKeys(), PayPalKeys(), AuthorizeNetKeys()}) {
        for (const auto& [field, value] : keys) everything[field] = value;
    }
    for (Processor processor : {Processor::Square, Processor::Stripe, Processor::PayPal, Processor::AuthorizeNet}) {
        for (Mode mode : {Mode::Test, Mode::Live}) {
            const std::string body = BuildPaymentConfigJson({processor, mode}, everything).ToString();
            for (const auto& [field, value] : everything) {
                if (GetKeyFieldInfo(field).secret) {
                    EXPECT_FALSE(Contains(body, value)) << DescribeProcessorMode({processor, mode}) << " leaked " << value;
                }
            }
        }
    }
}

TEST(ProcessorSettingsTest, PayPalAndAuthorizeNetCspNamesOnlyTheirOwnAddresses) {
    CspSources paypal = CspSourcesFor({Processor::PayPal, Mode::Live});
    EXPECT_FALSE(paypal.script.empty());
    EXPECT_FALSE(paypal.frame.empty());
    CspSources authorizeNetLive = CspSourcesFor({Processor::AuthorizeNet, Mode::Live});
    CspSources authorizeNetTest = CspSourcesFor({Processor::AuthorizeNet, Mode::Test});
    for (const CspSources* sources : {&paypal, &authorizeNetLive, &authorizeNetTest}) {
        for (const auto* list : {&sources->script, &sources->frame, &sources->connect, &sources->style, &sources->font}) {
            for (const std::string& address : *list) {
                EXPECT_FALSE(Contains(address, "square")) << address;
                EXPECT_FALSE(Contains(address, "stripe")) << address;
            }
        }
    }
    // Live never trusts Authorize.Net's sandbox, and the sandbox never its live site.
    for (const auto* list : {&authorizeNetLive.script, &authorizeNetLive.frame, &authorizeNetLive.connect}) {
        for (const std::string& address : *list) {
            EXPECT_FALSE(Contains(address, "test")) << address;
            EXPECT_TRUE(Contains(address, "authorize.net")) << address;
        }
    }
    for (const auto* list : {&authorizeNetTest.script, &authorizeNetTest.frame, &authorizeNetTest.connect}) {
        for (const std::string& address : *list) EXPECT_TRUE(Contains(address, "test")) << address;
    }
    // Stripe and Square no longer share anything with the new two.
    CspSources stripe = CspSourcesFor({Processor::Stripe, Mode::Live});
    for (const std::string& address : stripe.script) {
        EXPECT_FALSE(Contains(address, "paypal")) << address;
        EXPECT_FALSE(Contains(address, "authorize")) << address;
    }
}

TEST(ProcessorSettingsTest, PayPalAndAuthorizeNetKeyShapes) {
    EXPECT_EQ(CheckKeyShape(Mode::Test, KeyField::PayPalClientId, "AYPAYPALCLIENTIDVALUE"), "");
    EXPECT_FALSE(CheckKeyShape(Mode::Test, KeyField::PayPalClientId, "").empty());
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Live, KeyField::PayPalClientSecret, "two words"), "space"));
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Live, KeyField::PayPalWebhookId, "line\nbreak"), "line break"));
    EXPECT_EQ(CheckKeyShape(Mode::Live, KeyField::AuthorizeNetTransactionKey, "TRANSACTIONKEY9988"), "");
    EXPECT_FALSE(CheckKeyShape(Mode::Live, KeyField::AuthorizeNetClientKey, " ").empty());
    EXPECT_EQ(CheckKeyShape(Mode::Test, KeyField::AuthorizeNetSignatureKey, "ABCDEF0123456789abcdef"), "");
    EXPECT_TRUE(Contains(CheckKeyShape(Mode::Test, KeyField::AuthorizeNetSignatureKey, "not hex!"), "0-9"));
    EXPECT_FALSE(CheckKeyShape(Mode::Test, KeyField::AuthorizeNetSignatureKey, "").empty());
}

}  // namespace
}  // namespace Payments
