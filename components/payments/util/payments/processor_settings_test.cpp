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

}  // namespace
}  // namespace Payments
