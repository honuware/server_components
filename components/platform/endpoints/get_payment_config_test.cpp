#include "get_payment_config.h"

#include <string>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/payments/processor_settings_store.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "test/src/util/database_test_helper.h"
#include "util/json_value.h"
#include "util/secrets/secrets_helper.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

crow::response AskPaymentConfig(EndpointTestHelper& endpointHelper) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = "/api/payment_config";
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

void SaveStripeKeysAndSwitch(Transaction& transaction, TestDatabaseUtil& testDb) {
    Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
    const Payments::ProcessorMode pair{Payments::Processor::Stripe, Payments::Mode::Test};
    settings.SetKey(transaction, pair, Payments::KeyField::StripePublishableKey, "pk_test_PUBLISHABLE", 1);
    settings.SetKey(transaction, pair, Payments::KeyField::StripeSecretKey, "sk_test_SECRETVALUE1234", 1);
    settings.SetKey(transaction, pair, Payments::KeyField::StripeWebhookSecret, "whsec_WEBHOOKVALUE5678", 1);
    settings.RecordConnectionPassed(transaction, pair);
    ASSERT_EQ(settings.SwitchTo(transaction, pair), Payments::SwitchResult::Switched);
}

TEST(GetPaymentConfigTest, AStudioThatNeverChoseIsOnSquareInTestMode) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PaymentConfigDefault", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);

        crow::response resp = AskPaymentConfig(endpointHelper);
        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "application/json");
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "no-cache");
        // A cache between the server and browsers keeps one answer per site.
        EXPECT_EQ(resp.get_header_value("Vary"), "X-Honuware-Site, Host");
        const Json::Value config = Json::Value::FromText(resp.body);
        EXPECT_EQ(config["processor"].Get<std::string>(), "square");
        EXPECT_EQ(config["mode"].Get<std::string>(), "test");
        EXPECT_EQ(config["script_url"].Get<std::string>(), "https://sandbox.web.squarecdn.com/v1/square.js");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPaymentConfigTest, AnswersTheCurrentProcessorsPublicKeysAndNoSecret) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PaymentConfigStripe", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SaveStripeKeysAndSwitch(transaction, testDb);

        crow::response resp = AskPaymentConfig(endpointHelper);
        ASSERT_EQ(resp.code, 200) << resp.body;
        const Json::Value config = Json::Value::FromText(resp.body);
        EXPECT_EQ(config["processor"].Get<std::string>(), "stripe");
        EXPECT_EQ(config["publishable_key"].Get<std::string>(), "pk_test_PUBLISHABLE");
        EXPECT_EQ(config["script_url"].Get<std::string>(), "https://js.stripe.com/v3/");
        // No secret ever appears, in any form.
        EXPECT_FALSE(Contains(resp.body, "SECRETVALUE1234"));
        EXPECT_FALSE(Contains(resp.body, "WEBHOOKVALUE5678"));
        EXPECT_FALSE(Contains(resp.body, "sk_test"));
        EXPECT_FALSE(Contains(resp.body, "whsec"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPaymentConfigTest, PayPalAnswersItsClientIdAndNoSecret) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PaymentConfigPayPal", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
        const Payments::ProcessorMode pair{Payments::Processor::PayPal, Payments::Mode::Test};
        settings.SetKey(transaction, pair, Payments::KeyField::PayPalClientId, "AYCLIENTIDPUBLIC", 1);
        settings.SetKey(transaction, pair, Payments::KeyField::PayPalClientSecret, "EPAYPALSECRETVALUE", 1);
        settings.SetKey(transaction, pair, Payments::KeyField::PayPalWebhookId, "WEBHOOKIDVALUE99", 1);
        settings.RecordConnectionPassed(transaction, pair);
        ASSERT_EQ(settings.SwitchTo(transaction, pair), Payments::SwitchResult::Switched);

        crow::response resp = AskPaymentConfig(endpointHelper);
        ASSERT_EQ(resp.code, 200) << resp.body;
        const Json::Value config = Json::Value::FromText(resp.body);
        EXPECT_EQ(config["processor"].Get<std::string>(), "paypal");
        EXPECT_EQ(config["mode"].Get<std::string>(), "test");
        EXPECT_EQ(config["client_id"].Get<std::string>(), "AYCLIENTIDPUBLIC");
        EXPECT_EQ(config["script_url"].Get<std::string>(), "https://www.paypal.com/sdk/js");
        EXPECT_FALSE(Contains(resp.body, "EPAYPALSECRETVALUE"));
        EXPECT_FALSE(Contains(resp.body, "WEBHOOKIDVALUE99"));
        EXPECT_FALSE(Contains(resp.body, "client_secret"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPaymentConfigTest, AuthorizeNetAnswersItsPublicKeysAndTheModesScriptNeverTheTransactionKey) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PaymentConfigAuthorizeNet", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
        const Payments::ProcessorMode pair{Payments::Processor::AuthorizeNet, Payments::Mode::Test};
        settings.SetKey(transaction, pair, Payments::KeyField::AuthorizeNetApiLoginId, "LOGINIDPUBLIC", 1);
        settings.SetKey(transaction, pair, Payments::KeyField::AuthorizeNetTransactionKey, "TXKEYSECRETVALUE", 1);
        settings.SetKey(transaction, pair, Payments::KeyField::AuthorizeNetClientKey, "CLIENTKEYPUBLIC", 1);
        settings.SetKey(transaction, pair, Payments::KeyField::AuthorizeNetSignatureKey, "ABCDEF0123456789", 1);
        settings.RecordConnectionPassed(transaction, pair);
        ASSERT_EQ(settings.SwitchTo(transaction, pair), Payments::SwitchResult::Switched);

        crow::response resp = AskPaymentConfig(endpointHelper);
        ASSERT_EQ(resp.code, 200) << resp.body;
        const Json::Value config = Json::Value::FromText(resp.body);
        EXPECT_EQ(config["processor"].Get<std::string>(), "authorize_net");
        EXPECT_EQ(config["api_login_id"].Get<std::string>(), "LOGINIDPUBLIC");
        EXPECT_EQ(config["client_key"].Get<std::string>(), "CLIENTKEYPUBLIC");
        EXPECT_EQ(config["script_url"].Get<std::string>(), "https://jstest.authorize.net/v3/AcceptUI.js");
        EXPECT_FALSE(Contains(resp.body, "TXKEYSECRETVALUE"));
        EXPECT_FALSE(Contains(resp.body, "ABCDEF0123456789"));
        EXPECT_FALSE(Contains(resp.body, "transaction_key"));
        EXPECT_FALSE(Contains(resp.body, "signature_key"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPaymentConfigTest, SquareKeysSavedButNotCurrentAreNotSent) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PaymentConfigSquareToken", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
        const Payments::ProcessorMode square{Payments::Processor::Square, Payments::Mode::Test};
        settings.SetKey(transaction, square, Payments::KeyField::SquareApplicationId, "sandbox-sq0idb-APP", 1);
        settings.SetKey(transaction, square, Payments::KeyField::SquareLocationId, "LOC1", 1);
        settings.SetKey(transaction, square, Payments::KeyField::SquareAccessToken, "EAAATOKENVALUE", 1);
        SaveStripeKeysAndSwitch(transaction, testDb);

        crow::response resp = AskPaymentConfig(endpointHelper);
        ASSERT_EQ(resp.code, 200);
        EXPECT_FALSE(Contains(resp.body, "sandbox-sq0idb-APP"));
        EXPECT_FALSE(Contains(resp.body, "EAAATOKENVALUE"));

        // And Square's own answer has its IDs but never its token.
        settings.SetKey(transaction, square, Payments::KeyField::SquareAccessToken, "EAAATOKENVALUE", 2);
        settings.RecordConnectionPassed(transaction, square);
        ASSERT_EQ(settings.SwitchTo(transaction, square), Payments::SwitchResult::Switched);
        crow::response squareResp = AskPaymentConfig(endpointHelper);
        ASSERT_EQ(squareResp.code, 200);
        EXPECT_TRUE(Contains(squareResp.body, "sandbox-sq0idb-APP"));
        EXPECT_TRUE(Contains(squareResp.body, "LOC1"));
        EXPECT_FALSE(Contains(squareResp.body, "EAAATOKENVALUE"));
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
