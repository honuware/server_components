#include "post_paypal_webhook.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/payments/processor_settings_store.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "test/src/util/database_test_helper.h"
#include "util/http/http_client_test_util.h"
#include "util/paypal/paypal_webhook.h"
#include "util/secrets/secrets_helper.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

class RecordingHandler : public PayPal::WebhookEventHandler {
public:
    void HandleEvent(const PayPal::WebhookEvent& event) override {
        if (throwOnEvent) throw std::runtime_error("database is down");
        events.push_back(event);
    }
    std::vector<PayPal::WebhookEvent> events;
    bool throwOnEvent = false;
};

constexpr const char* kBody =
    R"({"id":"WH-1","event_type":"PAYMENT.CAPTURE.COMPLETED","resource_type":"capture","resource":{"id":"CAP-1"}})";

struct Headers {
    std::string id = "tid-1";
    std::string time = "2026-12-20T10:00:00Z";
    std::string sig = "c2ln";
    std::string cert = "https://api.sandbox.paypal.com/v1/notifications/certs/CERT-1";
    std::string algo = "SHA256withRSA";
};

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

crow::response PostWebhook(
    EndpointTestHelper& endpointHelper, const std::string& body, const Headers& headers) {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = "/api/paypal/webhook";
    req.body = body;
    if (!headers.id.empty()) req.add_header("PAYPAL-TRANSMISSION-ID", headers.id);
    if (!headers.time.empty()) req.add_header("PAYPAL-TRANSMISSION-TIME", headers.time);
    if (!headers.sig.empty()) req.add_header("PAYPAL-TRANSMISSION-SIG", headers.sig);
    if (!headers.cert.empty()) req.add_header("PAYPAL-CERT-URL", headers.cert);
    if (!headers.algo.empty()) req.add_header("PAYPAL-AUTH-ALGO", headers.algo);
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

void SavePayPalKeys(
    Transaction& transaction, TestDatabaseUtil& testDb, Payments::Mode mode, const std::string& tag) {
    Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
    const Payments::ProcessorMode pair{Payments::Processor::PayPal, mode};
    settings.SetKey(transaction, pair, Payments::KeyField::PayPalClientId, "CLIENTID" + tag, 1);
    settings.SetKey(transaction, pair, Payments::KeyField::PayPalClientSecret, "CLIENTSECRET" + tag, 1);
    settings.SetKey(transaction, pair, Payments::KeyField::PayPalWebhookId, "WEBHOOKID" + tag, 1);
}

// A PayPal that hands out a token and says SUCCESS for the webhook IDs in
// `genuine`; with `refuseLive`, the live app's keys are refused.
struct FakePayPal {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    std::vector<std::string> genuine;
    std::vector<std::string> verifiedAgainst;

    FakePayPal() {
        http->SetResponseHandler([this](const Http::HttpRequest& request) {
            Http::HttpResponse response;
            response.statusCode = 200;
            if (Contains(request.url, "/v1/oauth2/token")) {
                // The live app's token request is the one that goes to the live host.
                if (refuseLive && Contains(request.url, "api-m.paypal.com")) {
                    response.statusCode = 401;
                    response.body = R"({"error":"invalid_client","error_description":"Client Authentication failed"})";
                } else {
                    response.body = R"({"access_token":"TOKEN","expires_in":32400})";
                }
                return response;
            }
            Json::Value body = Json::Value::FromText(request.body);
            const std::string webhookId = body["webhook_id"].Get<std::string>();
            verifiedAgainst.push_back(webhookId);
            const bool ok = std::find(genuine.begin(), genuine.end(), webhookId) != genuine.end();
            response.body = ok ? R"({"verification_status":"SUCCESS"})" : R"({"verification_status":"FAILURE"})";
            return response;
        });
    }
    bool refuseLive = false;
};

template <typename Body>
void WithWebhook(const char* name, Body body) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        auto handler = std::make_shared<RecordingHandler>();
        endpointHelper.GetWebApp().SetService<PayPal::WebhookEventHandler>(handler);
        auto paypal = std::make_shared<FakePayPal>();
        endpointHelper.GetWebApp().SetService<Http::HttpClient>(paypal->http);
        body(transaction, testDb, endpointHelper, *handler, *paypal);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PayPalWebhookEndpointTest, AnEventPayPalVouchesForReachesTheHandler) {
    WithWebhook("PayPalWebhookVerified", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                            EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                            FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};

        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{});

        ASSERT_EQ(resp.code, 200) << resp.body;
        ASSERT_EQ(handler.events.size(), 1u);
        EXPECT_EQ(handler.events[0].id, "WH-1");
        EXPECT_EQ(handler.events[0].eventType, "PAYMENT.CAPTURE.COMPLETED");
        EXPECT_EQ(handler.events[0].resource["id"].Get<std::string>(), "CAP-1");
        // PayPal was shown the studio's own webhook ID, and the event as it came.
        EXPECT_EQ(paypal.verifiedAgainst, std::vector<std::string>({"WEBHOOKIDTEST"}));
        const Http::HttpRequest& verify = paypal.http->GetRequests().back();
        EXPECT_TRUE(Contains(verify.body, std::string("\"webhook_event\":") + kBody));
        EXPECT_TRUE(Contains(verify.body, "\"transmission_id\":\"tid-1\""));
    });
}

TEST(PayPalWebhookEndpointTest, TheLiveAppIsTriedFirstAndTheTestAppAfter) {
    WithWebhook("PayPalWebhookBothApps", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                            EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                            FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Live, "LIVE");
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};

        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{});

        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(paypal.verifiedAgainst, std::vector<std::string>({"WEBHOOKIDLIVE", "WEBHOOKIDTEST"}));
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

TEST(PayPalWebhookEndpointTest, LiveKeysPayPalRefusesDoNotStopTheTestAppFromVerifying) {
    WithWebhook("PayPalWebhookLiveKeysBad", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                               EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                               FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Live, "LIVE");
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.refuseLive = true;
        paypal.genuine = {"WEBHOOKIDTEST"};

        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{});

        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

TEST(PayPalWebhookEndpointTest, AnEventPayPalDoesNotVouchForIsRefusedAndNothingIsHandled) {
    WithWebhook("PayPalWebhookNotVerified", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                               EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                               FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {};

        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{});

        EXPECT_EQ(resp.code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PayPalWebhookEndpointTest, ARequestMissingAHeaderIsRefusedWithoutAskingPayPal) {
    WithWebhook("PayPalWebhookMissingHeader", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                 EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                                 FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        for (int which = 0; which < 5; ++which) {
            Headers headers;
            std::string* fields[] = {&headers.id, &headers.time, &headers.sig, &headers.cert, &headers.algo};
            fields[which]->clear();
            EXPECT_EQ(PostWebhook(endpointHelper, kBody, headers).code, 400) << which;
        }
        EXPECT_EQ(paypal.http->GetRequestCount(), 0u);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PayPalWebhookEndpointTest, ACertificateThatIsNotPayPalsIsRefusedWithoutAskingPayPal) {
    WithWebhook("PayPalWebhookForeignCert", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                               EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                               FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        Headers headers;
        headers.cert = "https://evil.example/certs/1";
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, headers).code, 400);
        EXPECT_EQ(paypal.http->GetRequestCount(), 0u);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PayPalWebhookEndpointTest, ABodyThatIsNotAnEventIsRefusedWithoutAskingPayPal) {
    WithWebhook("PayPalWebhookNotAnEvent", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                              EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                              FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        EXPECT_EQ(PostWebhook(endpointHelper, "{\"hello\":\"world\"}", Headers{}).code, 400);
        EXPECT_EQ(paypal.http->GetRequestCount(), 0u);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PayPalWebhookEndpointTest, AStudioWithNoPayPalKeysAcceptsNothing) {
    WithWebhook("PayPalWebhookNoKeys", [](Transaction&, TestDatabaseUtil&, EndpointTestHelper& endpointHelper,
                                          RecordingHandler& handler, FakePayPal& paypal) {
        paypal.genuine = {"WEBHOOKIDTEST"};
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 400);
        EXPECT_EQ(paypal.http->GetRequestCount(), 0u);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PayPalWebhookEndpointTest, AStudioMissingItsWebhookIdAcceptsNothing) {
    WithWebhook("PayPalWebhookNoWebhookId", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                               EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                               FakePayPal& paypal) {
        Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
        const Payments::ProcessorMode pair{Payments::Processor::PayPal, Payments::Mode::Test};
        settings.SetKey(transaction, pair, Payments::KeyField::PayPalClientId, "CLIENTIDTEST", 1);
        settings.SetKey(transaction, pair, Payments::KeyField::PayPalClientSecret, "CLIENTSECRETTEST", 1);
        paypal.genuine = {""};
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 400);
        EXPECT_EQ(paypal.http->GetRequestCount(), 0u);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PayPalWebhookEndpointTest, AHandlerThatFailsMakesPayPalSendItAgain) {
    WithWebhook("PayPalWebhookHandlerFails", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                                FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        handler.throwOnEvent = true;
        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{});
        EXPECT_EQ(resp.code, 500);
        // The database's own words are not in the answer.
        EXPECT_EQ(resp.body.find("database is down"), std::string::npos);
    });
}

TEST(PayPalWebhookEndpointTest, WithNoHandlerRegisteredAVerifiedEventIsAcknowledged) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PayPalWebhookNoHandler", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        auto paypal = std::make_shared<FakePayPal>();
        paypal->genuine = {"WEBHOOKIDTEST"};
        endpointHelper.GetWebApp().SetService<Http::HttpClient>(paypal->http);
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
