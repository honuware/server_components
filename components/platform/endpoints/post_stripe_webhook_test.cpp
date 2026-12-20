#include "post_stripe_webhook.h"

#include <ctime>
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
#include "util/secrets/secrets_helper.h"
#include "util/stripe/stripe_webhook.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

constexpr const char* kTestSecret = "whsec_TESTMODESECRET";
constexpr const char* kLiveSecret = "whsec_LIVEMODESECRET";

class RecordingHandler : public Stripe::WebhookEventHandler {
public:
    void HandleEvent(const Stripe::WebhookEvent& event) override {
        if (throwOnEvent) throw std::runtime_error("database is down");
        events.push_back(event);
    }
    std::vector<Stripe::WebhookEvent> events;
    bool throwOnEvent = false;
};

std::string EventBody(bool livemode) {
    return std::string(R"({"id":"evt_1","type":"payment_intent.succeeded","livemode":)") +
        (livemode ? "true" : "false") +
        R"(,"data":{"object":{"id":"pi_1","status":"succeeded"}}})";
}

int64_t Now() { return static_cast<int64_t>(std::time(nullptr)); }

crow::response PostWebhook(
    EndpointTestHelper& endpointHelper, const std::string& body, const std::string& signature) {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = "/api/stripe/webhook";
    req.body = body;
    if (!signature.empty()) req.add_header("Stripe-Signature", signature);
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

void SaveWebhookSecret(
    Transaction& transaction, TestDatabaseUtil& testDb, Payments::Mode mode, const char* secret) {
    Payments::ProcessorSettings settings(Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper()));
    settings.SetKey(
        transaction, {Payments::Processor::Stripe, mode}, Payments::KeyField::StripeWebhookSecret,
        secret, 1);
}

// Runs `body` with the test harness's server config, a transaction, and a
// recording handler registered.
template <typename Body>
void WithWebhook(const char* name, Body body) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        auto handler = std::make_shared<RecordingHandler>();
        endpointHelper.GetWebApp().SetService<Stripe::WebhookEventHandler>(handler);
        body(transaction, testDb, endpointHelper, *handler);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PostStripeWebhookTest, ASignedEventReachesTheHandler) {
    WithWebhook("WebhookSigned", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                    EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        const std::string body = EventBody(false);

        crow::response resp = PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kTestSecret, Now()));

        ASSERT_EQ(resp.code, 200) << resp.body;
        ASSERT_EQ(handler.events.size(), 1u);
        EXPECT_EQ(handler.events[0].id, "evt_1");
        EXPECT_EQ(handler.events[0].type, "payment_intent.succeeded");
        EXPECT_EQ(handler.events[0].object["id"].Get<std::string>(), "pi_1");
    });
}

TEST(PostStripeWebhookTest, ALiveEventSignedWithTheLiveSecretIsAccepted) {
    WithWebhook("WebhookLive", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                  EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Live, kLiveSecret);
        const std::string body = EventBody(true);

        crow::response resp = PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kLiveSecret, Now()));

        ASSERT_EQ(resp.code, 200) << resp.body;
        ASSERT_EQ(handler.events.size(), 1u);
        EXPECT_TRUE(handler.events[0].livemode);
    });
}

TEST(PostStripeWebhookTest, ALiveEventSignedWithTheTestSecretIsRefused) {
    WithWebhook("WebhookModeMismatch", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                          EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        const std::string body = EventBody(true);

        crow::response resp = PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kTestSecret, Now()));

        EXPECT_EQ(resp.code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostStripeWebhookTest, ABadSignatureIsRefusedAndNothingIsHandled) {
    WithWebhook("WebhookBadSignature", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                          EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        const std::string body = EventBody(false);

        crow::response forged = PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, "whsec_NOTOURS", Now()));
        EXPECT_EQ(forged.code, 400);

        crow::response tampered = PostWebhook(
            endpointHelper, EventBody(false) + " ", Stripe::MakeSignatureHeader(body, kTestSecret, Now()));
        EXPECT_EQ(tampered.code, 400);

        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostStripeWebhookTest, ARequestWithNoSignatureIsRefused) {
    WithWebhook("WebhookNoSignature", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                         EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        EXPECT_EQ(PostWebhook(endpointHelper, EventBody(false), "").code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostStripeWebhookTest, AStudioWithNoWebhookSecretAcceptsNothing) {
    WithWebhook("WebhookNoSecret", [](Transaction&, TestDatabaseUtil&,
                                      EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        const std::string body = EventBody(false);
        // Signed with an empty secret: must not count as verified.
        EXPECT_EQ(PostWebhook(endpointHelper, body, Stripe::MakeSignatureHeader(body, "", Now())).code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostStripeWebhookTest, AnOldSignedRequestCannotBeReplayed) {
    WithWebhook("WebhookReplay", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                    EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        const std::string body = EventBody(false);
        crow::response resp = PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kTestSecret, Now() - 3600));
        EXPECT_EQ(resp.code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostStripeWebhookTest, ASignedBodyThatIsNotAnEventIsRefused) {
    WithWebhook("WebhookNotAnEvent", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                        EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        const std::string body = "{\"hello\":\"world\"}";
        EXPECT_EQ(PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kTestSecret, Now())).code, 400);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostStripeWebhookTest, AHandlerThatFailsMakesStripeSendItAgain) {
    WithWebhook("WebhookHandlerFails", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                          EndpointTestHelper& endpointHelper, RecordingHandler& handler) {
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        handler.throwOnEvent = true;
        const std::string body = EventBody(false);
        crow::response resp = PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kTestSecret, Now()));
        EXPECT_EQ(resp.code, 500);
        // The database's own words are not in the answer.
        EXPECT_EQ(resp.body.find("database is down"), std::string::npos);
    });
}

TEST(PostStripeWebhookTest, WithNoHandlerRegisteredAVerifiedEventIsAcknowledged) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WebhookNoHandler", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.UseDatabaseSecrets(transaction);
        SaveWebhookSecret(transaction, testDb, Payments::Mode::Test, kTestSecret);
        const std::string body = EventBody(false);
        EXPECT_EQ(PostWebhook(
            endpointHelper, body, Stripe::MakeSignatureHeader(body, kTestSecret, Now())).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
