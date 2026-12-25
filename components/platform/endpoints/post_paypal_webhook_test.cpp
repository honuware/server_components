#include "post_paypal_webhook.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/payments/processor_settings_store.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/login_attempts.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "test/src/util/database_test_helper.h"
#include "util/http/http_client_test_util.h"
#include "util/paypal/paypal_webhook.h"
#include "util/secrets/secret_keys.h"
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
    EndpointTestHelper& endpointHelper, const std::string& body, const Headers& headers,
    const std::string& ip = "") {
    crow::request req;
    req.remote_ip_address = ip;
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
            if (onRequest) onRequest();
            if (outage) {
                if (std::optional<Http::HttpResponse> failure = outage(request)) return *failure;
            }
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
    // Runs as each request reaches PayPal.
    std::function<void()> onRequest;
    // While set, what PayPal answers instead (nothing: its usual answer). It
    // throws for a request that never reaches PayPal.
    std::function<std::optional<Http::HttpResponse>(const Http::HttpRequest&)> outage;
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

// Passes everything on to another provider, and knows whether a transaction is
// running.
class WatchedTransactionProvider : public TransactionProvider {
public:
    explicit WatchedTransactionProvider(TransactionProviderPtr inner) : inner_(std::move(inner)) {}

    void RunInTransaction(DatabaseFunc databaseFunc) override {
        inner_->RunInTransaction([&](Transaction& transaction) {
            struct Running {
                explicit Running(int& count) : count_(count) { ++count_; }
                ~Running() { --count_; }
                int& count_;
            } running(running_);
            ++transactions;
            databaseFunc(transaction);
        });
    }

    bool IsRunning() const { return running_ > 0; }
    int transactions = 0;

private:
    TransactionProviderPtr inner_;
    int running_ = 0;
};

// Puts a WatchedTransactionProvider in front of the test studio's own.
std::shared_ptr<WatchedTransactionProvider> WatchTransactions(EndpointTestHelper& endpointHelper) {
    WebApp& webApp = endpointHelper.GetWebApp();
    std::optional<Tenancy::TenantContext> tenant =
        webApp.GetTenantResolver()->Resolve(EndpointTestHelper::kDefaultTestSiteKey);
    Tenancy::TenantResourcesPtr resources =
        webApp.GetTenantResourceRegistry()->GetOrCreate(tenant.value());
    auto watched = std::make_shared<WatchedTransactionProvider>(resources->transactionProvider);
    resources->transactionProvider = watched;
    return watched;
}

int CountTokenRequests(const FakePayPal& paypal) {
    const auto& requests = paypal.http->GetRequests();
    return static_cast<int>(std::count_if(requests.begin(), requests.end(), [](const auto& request) {
        return Contains(request.url, "/v1/oauth2/token");
    }));
}

TEST(PostPayPalWebhookTest, VerifiesOutsideTheTransaction) {
    WithWebhook("PayPalWebhookOutsideTransaction", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                      EndpointTestHelper& endpointHelper,
                                                      RecordingHandler& handler, FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Live, "LIVE");
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        std::shared_ptr<WatchedTransactionProvider> provider = WatchTransactions(endpointHelper);
        int calls = 0;
        int callsInsideATransaction = 0;
        paypal.onRequest = [&] {
            ++calls;
            if (provider->IsRunning()) ++callsInsideATransaction;
        };

        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1");

        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(handler.events.size(), 1u);
        EXPECT_GT(provider->transactions, 0);
        // A token and a verification for each app.
        EXPECT_EQ(calls, 4);
        EXPECT_EQ(callsInsideATransaction, 0);
    });
}

TEST(PostPayPalWebhookTest, ForgedHeadersReuseTheAccessToken) {
    WithWebhook("PayPalWebhookReusesToken", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                               EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                               FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");

        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 400);
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 400);

        EXPECT_EQ(paypal.verifiedAgainst.size(), 2u);
        EXPECT_EQ(CountTokenRequests(paypal), 1);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostPayPalWebhookTest, NewKeysAreUsedAsSoonAsTheyAreSaved) {
    WithWebhook("PayPalWebhookNewKeys", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                           EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                           FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "OLD");
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 400);

        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "NEW");
        paypal.genuine = {"WEBHOOKIDNEW"};
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}).code, 200);
        // The kept token belonged to the old app, so the new one gets its own.
        EXPECT_EQ(CountTokenRequests(paypal), 2);
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

TEST(PostPayPalWebhookTest, ForgedRequestsAreLimitedPerAddress) {
    WithWebhook("PayPalWebhookLimited", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                           EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                           FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper())
            ->AddSecret(transaction, Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow, "3");

        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 400) << i;
        }
        const size_t callsBefore = paypal.http->GetRequestCount();
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 429);
        EXPECT_EQ(paypal.http->GetRequestCount(), callsBefore);
        EXPECT_TRUE(handler.events.empty());

        // PayPal's own address is another one, and still gets through.
        paypal.genuine = {"WEBHOOKIDTEST"};
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.2").code, 200);
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

TEST(PostPayPalWebhookTest, AnEventStillBeingCheckedCountsAgainstItsAddress) {
    WithWebhook("PayPalWebhookLimitedInFlight", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                   EndpointTestHelper& endpointHelper, RecordingHandler&,
                                                   FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        int64_t countedWhileAsking = -1;
        paypal.onRequest = [&] {
            countedWhileAsking = attempts.RecentFailureCountForIp(
                transaction, "10.0.0.1", DbSchema::kLoginAttemptsKindPayPalWebhook, 60LL * 1000000LL);
        };
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 400);
        EXPECT_EQ(countedWhileAsking, 1);
    });
}

TEST(PostPayPalWebhookTest, EventsPayPalVouchesForAreNeverLimited) {
    WithWebhook("PayPalWebhookGenuineNotLimited", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                     EndpointTestHelper& endpointHelper,
                                                     RecordingHandler& handler, FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper())
            ->AddSecret(transaction, Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow, "2");
        for (int i = 0; i < 5; ++i) {
            EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 200) << i;
        }
        EXPECT_EQ(handler.events.size(), 5u);
    });
}

Http::HttpResponse Answer(int statusCode, const std::string& body) {
    Http::HttpResponse response;
    response.statusCode = statusCode;
    response.body = body;
    return response;
}

// With a limit of one event: a genuine event arrives while PayPal is failing as
// `outage` says, then PayPal recovers and sends it again from the same address.
void ExpectAnOutageDoesNotCount(
    const char* name,
    std::function<std::optional<Http::HttpResponse>(const Http::HttpRequest&)> outage) {
    WithWebhook(name, [&](Transaction& transaction, TestDatabaseUtil& testDb,
                          EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                          FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper())
            ->AddSecret(transaction, Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow, "1");

        paypal.outage = outage;
        // Not a 400: PayPal sends an event again until it is answered 2xx.
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 500);
        EXPECT_GT(paypal.http->GetRequestCount(), 0u);
        EXPECT_TRUE(handler.events.empty());

        paypal.outage = nullptr;
        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1");
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

// One test per way of failing, as each waits out the PayPal client's retries.
TEST(PostPayPalWebhookTest, AnEventPayPalFailsToCheckIsNotCounted) {
    ExpectAnOutageDoesNotCount("PayPalWebhookVerify503", [](const Http::HttpRequest& request) {
        return Contains(request.url, "verify-webhook-signature")
            ? std::optional(Answer(503, R"({"name":"SERVICE_UNAVAILABLE","message":"Try later."})"))
            : std::nullopt;
    });
}

TEST(PostPayPalWebhookTest, AnEventPayPalIsTooBusyToCheckIsNotCounted) {
    ExpectAnOutageDoesNotCount("PayPalWebhookVerify429", [](const Http::HttpRequest& request) {
        return Contains(request.url, "verify-webhook-signature")
            ? std::optional(Answer(429, R"({"name":"RATE_LIMIT_REACHED","message":"Too many requests."})"))
            : std::nullopt;
    });
}

TEST(PostPayPalWebhookTest, AnEventIsNotCountedWhenPayPalCannotBeReachedForAToken) {
    ExpectAnOutageDoesNotCount(
        "PayPalWebhookTokenTimeout",
        [](const Http::HttpRequest& request) -> std::optional<Http::HttpResponse> {
            if (Contains(request.url, "/v1/oauth2/token")) throw std::runtime_error("timed out");
            return std::nullopt;
        });
}

// Forged headers PayPal calls malformed are an answer about the event, so they
// can't be used to get round the limit.
TEST(PostPayPalWebhookTest, AnEventPayPalRejectsAsMalformedIsCounted) {
    WithWebhook("PayPalWebhookMalformed", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                             EndpointTestHelper& endpointHelper, RecordingHandler& handler,
                                             FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper())
            ->AddSecret(transaction, Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow, "1");
        paypal.outage = [](const Http::HttpRequest& request) {
            return Contains(request.url, "verify-webhook-signature")
                ? std::optional(Answer(400, R"({"name":"VALIDATION_ERROR","message":"Invalid data."})"))
                : std::nullopt;
        };

        EXPECT_NE(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 200);
        const size_t callsBefore = paypal.http->GetRequestCount();
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 429);
        EXPECT_EQ(paypal.http->GetRequestCount(), callsBefore);
        EXPECT_TRUE(handler.events.empty());
    });
}

// The same when PayPal's first try at the check failed: only its answer counts.
TEST(PostPayPalWebhookTest, AnEventPayPalRejectsAsMalformedAfterAnOutageIsCounted) {
    WithWebhook("PayPalWebhookMalformedAfter503", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                     EndpointTestHelper& endpointHelper,
                                                     RecordingHandler& handler, FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper())
            ->AddSecret(transaction, Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow, "1");
        int checks = 0;
        paypal.outage = [&checks](const Http::HttpRequest& request) -> std::optional<Http::HttpResponse> {
            if (!Contains(request.url, "verify-webhook-signature")) return std::nullopt;
            return ++checks == 1
                ? Answer(503, R"({"name":"SERVICE_UNAVAILABLE","message":"Try later."})")
                : Answer(400, R"({"name":"VALIDATION_ERROR","message":"Invalid data."})");
        };

        EXPECT_NE(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 200);
        EXPECT_EQ(checks, 2);
        EXPECT_EQ(PostWebhook(endpointHelper, kBody, Headers{}, "10.0.0.1").code, 429);
        EXPECT_EQ(checks, 2);
        EXPECT_TRUE(handler.events.empty());
    });
}

TEST(PostPayPalWebhookTest, TheTestAppIsTriedWhenTheLiveOneIsRefusedAfterAnOutage) {
    WithWebhook("PayPalWebhookLive403After503", [](Transaction& transaction, TestDatabaseUtil& testDb,
                                                   EndpointTestHelper& endpointHelper,
                                                   RecordingHandler& handler, FakePayPal& paypal) {
        SavePayPalKeys(transaction, testDb, Payments::Mode::Live, "LIVE");
        SavePayPalKeys(transaction, testDb, Payments::Mode::Test, "TEST");
        paypal.genuine = {"WEBHOOKIDTEST"};
        int liveChecks = 0;
        paypal.outage = [&liveChecks](const Http::HttpRequest& request) -> std::optional<Http::HttpResponse> {
            if (!Contains(request.url, "api-m.paypal.com") ||
                !Contains(request.url, "verify-webhook-signature")) {
                return std::nullopt;
            }
            return ++liveChecks == 1
                ? Answer(503, R"({"name":"SERVICE_UNAVAILABLE","message":"Try later."})")
                : Answer(403, R"({"name":"NOT_AUTHORIZED","message":"Not allowed."})");
        };

        crow::response resp = PostWebhook(endpointHelper, kBody, Headers{});
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(liveChecks, 2);
        EXPECT_EQ(handler.events.size(), 1u);
    });
}

}  // namespace
}  // namespace Endpoints
