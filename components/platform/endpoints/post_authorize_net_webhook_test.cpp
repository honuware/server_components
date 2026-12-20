#include "post_authorize_net_webhook.h"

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
#include "util/authorize_net/authorize_net_webhook.h"
#include "util/secrets/secrets_helper.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

constexpr const char* kTestKey = "AAAA0000AAAA0000AAAA0000AAAA0000";
constexpr const char* kLiveKey = "BBBB1111BBBB1111BBBB1111BBBB1111";
constexpr const char* kBody =
    R"({"notificationId":"n-1","eventType":"net.authorize.payment.authcapture.created","eventDate":"2026-12-20T10:00:00Z","webhookId":"w-1","payload":{"id":"2149186848"}})";

class RecordingHandler : public AuthorizeNet::WebhookEventHandler {
public:
    void HandleEvent(const AuthorizeNet::WebhookEvent& event) override {
        if (throwOnEvent) throw std::runtime_error("database is down");
        events.push_back(event);
    }
    std::vector<AuthorizeNet::WebhookEvent> events;
    bool throwOnEvent = false;
};

crow::response PostWebhook(
    EndpointTestHelper& endpointHelper, const std::string& body, const std::string& signature) {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = "/api/authorize_net/webhook";
    req.body = body;
    if (!signature.empty()) req.add_header("X-ANET-Signature", signature);
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

void SaveSignatureKey(
    Transaction& transaction, TestDatabaseUtil& testDb, Payments::Mode mode, const char* key) {
    Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
    settings.SetKey(
        transaction, {Payments::Processor::AuthorizeNet, mode}, Payments::KeyField::AuthorizeNetSignatureKey,
        key, 1);
}

template <typename Body>
void WithWebhook(const char* name, Body body) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        auto handler = std::make_shared<RecordingHandler>();
        endpointHelper.GetWebApp().SetService<AuthorizeNet::WebhookEventHandler>(handler);
        body(transaction, testDb, endpointHelper, *handler);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(AuthorizeNetWebhookEndpointTest, ASignedEventReachesTheHandler) {
    WithWebhook("AnetWebhookSigned", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                        EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);
        crow::response resp = PostWebhook(endpointHelper, kBody, AuthorizeNet::MakeSignatureHeader(kBody, kTestKey));

        ASSERT_EQ(resp.code, 200) << resp.body;
        ASSERT_EQ(handler.events.size(), 1u);
        EXPECT_EQ(handler.events[0].notificationId, "n-1");
        EXPECT_EQ(handler.events[0].eventType, "net.authorize.payment.authcapture.created");
        EXPECT_EQ(handler.events[0].payload["id"].Get<std::string>(), "2149186848");
    });
}

TEST(AuthorizeNetWebhookEndpointTest, AnEventSignedWithTheLiveKeyIsAccepted) {
    WithWebhook("AnetWebhookLive", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                      EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);
        SaveSignatureKey(transaction, testDb, Payments::Mode::Live, kLiveKey);
        crow::response resp = PostWebhook(endpointHelper, kBody, AuthorizeNet::MakeSignatureHeader(kBody, kLiveKey));
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

TEST(AuthorizeNetWebhookEndpointTest, ABadSignatureIsRefusedAndNothingIsHandled) {
    WithWebhook("AnetWebhookBadSignature", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                              EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);

        crow::response forged = PostWebhook(endpointHelper, kBody, AuthorizeNet::MakeSignatureHeader(kBody, "NOTOURS"));
        EXPECT_EQ(forged.code, 400);

        crow::response tampered = PostWebhook(
            endpointHelper, std::string(kBody) + " ", AuthorizeNet::MakeSignatureHeader(kBody, kTestKey));
        EXPECT_EQ(tampered.code, 400);

        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(AuthorizeNetWebhookEndpointTest, ARequestWithNoSignatureIsRefused) {
    WithWebhook("AnetWebhookNoSignature", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                             EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, "").code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(AuthorizeNetWebhookEndpointTest, AStudioWithNoSignatureKeyAcceptsNothing) {
    WithWebhook("AnetWebhookNoKey", [](Transaction&, TestDatabaseUtil&, EndpointTestHelper& endpointHelper,
                                       RecordingHandler& handler) {
        // Signed with an empty key: must not count as verified.
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, AuthorizeNet::MakeSignatureHeader(kBody, "")).code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(AuthorizeNetWebhookEndpointTest, ASignedBodyThatIsNotANotificationIsRefused) {
    WithWebhook("AnetWebhookNotAnEvent", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                            EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);
        const std::string body = "{\"hello\":\"world\"}";
        EXPECT_EQ(PostWebhook(endpointHelper, body, AuthorizeNet::MakeSignatureHeader(body, kTestKey)).code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(AuthorizeNetWebhookEndpointTest, AHandlerThatFailsMakesAuthorizeNetSendItAgain) {
    WithWebhook("AnetWebhookHandlerFails", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                              EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);
        handler.throwOnEvent = true;
        crow::response resp = PostWebhook(endpointHelper, kBody, AuthorizeNet::MakeSignatureHeader(kBody, kTestKey));
        EXPECT_EQ(resp.code, 500);
        EXPECT_EQ(resp.body.find("database is down"), std::string::npos);
    });
}

TEST(AuthorizeNetWebhookEndpointTest, WithNoHandlerRegisteredAVerifiedEventIsAcknowledged) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AnetWebhookNoHandler", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SaveSignatureKey(transaction, testDb, Payments::Mode::Test, kTestKey);
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, AuthorizeNet::MakeSignatureHeader(kBody, kTestKey)).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
