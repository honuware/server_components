#include "post_paypal_webhook.h"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <vector>

#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/proxy_trust.h"
#include "business_logic/payments/processor_settings_store.h"
#include "db_schema/login_attempts.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "util/error_response.h"
#include "util/http/http_client.h"
#include "util/logging.h"
#include "util/paypal/paypal_client.h"
#include "util/paypal/paypal_client_cache.h"
#include "util/paypal/paypal_webhook.h"

namespace Endpoints {

namespace {

void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        Json::Value answer = PostPayPalWebhook(*webApp, endpointAuthHelper, req, resp);
        if (resp.code == 200) {
            resp.set_header("Content-Type", "application/json");
            resp.write(answer.ToString());
        }
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

// One of the studio's PayPal apps, with everything needed to check a webhook.
struct PayPalApp {
    Payments::Mode mode = Payments::Mode::Live;
    std::string clientId;
    std::string clientSecret;
    std::string webhookId;
};

// The studio's apps that have all their keys, live first.
std::vector<PayPalApp> ReadPayPalApps(Transaction& transaction, Secrets::SecretsHelperPtr secrets) {
    std::vector<PayPalApp> apps;
    Payments::ProcessorSettings settings(secrets);
    for (Payments::Mode mode : {Payments::Mode::Live, Payments::Mode::Test}) {
        Payments::ProcessorKeys keys = settings.GetKeys(transaction, {Payments::Processor::PayPal, mode});
        if (!Payments::HasAllKeys(Payments::Processor::PayPal, keys)) {
            continue;
        }
        apps.push_back({
            mode,
            keys[Payments::KeyField::PayPalClientId],
            keys[Payments::KeyField::PayPalClientSecret],
            keys[Payments::KeyField::PayPalWebhookId],
        });
    }
    return apps;
}

// Whether PayPal says one of `apps` was sent this event. Calls PayPal, which
// can take minutes when it is slow: never call this inside a transaction.
bool PayPalVouchesFor(
    WebApp& webApp,
    const EndpointAuthHelper& endpointAuthHelper,
    const std::vector<PayPalApp>& apps,
    const PayPal::PayPalExtras::WebhookHeaders& headers,
    const std::string& body) {
    const Tenancy::TenantContext& tenant = endpointAuthHelper.GetTenantContext();
    const std::string studio = tenant.siteKey + "|" + tenant.databaseName;
    for (const PayPalApp& app : apps) {
        Payments::ProcessorClientPtr client = webApp.GetPayPalClientCache().Get(
            studio, app.mode, app.clientId, app.clientSecret, webApp.GetService<Http::HttpClient>());
        try {
            if (PayPal::AsPayPalExtras(client)->VerifyWebhook(headers, body, app.webhookId)) {
                return true;
            }
        } catch (const Payments::AuthenticationException&) {
            // These keys are wrong: the other app may be the right one.
        }
    }
    return false;
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/paypal/webhook")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

Json::Value PostPayPalWebhook(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    PayPal::PayPalExtras::WebhookHeaders headers;
    headers.transmissionId = req.get_header_value(std::string(PayPal::kTransmissionIdHeader));
    headers.transmissionTime = req.get_header_value(std::string(PayPal::kTransmissionTimeHeader));
    headers.transmissionSig = req.get_header_value(std::string(PayPal::kTransmissionSigHeader));
    headers.certUrl = req.get_header_value(std::string(PayPal::kCertUrlHeader));
    headers.authAlgo = req.get_header_value(std::string(PayPal::kAuthAlgoHeader));

    if (headers.transmissionId.empty() || headers.transmissionTime.empty() ||
        headers.transmissionSig.empty() || headers.certUrl.empty() || headers.authAlgo.empty() ||
        !PayPal::IsPayPalCertUrl(headers.certUrl)) {
        LogWarning() << "event=paypal_webhook_refused reason=headers\n";
        resp = ErrorResponse::BadRequest("The webhook is not signed by PayPal.");
        return {};
    }
    std::optional<PayPal::WebhookEvent> event = PayPal::ParseWebhookEvent(req.body);
    if (!event.has_value()) {
        resp = ErrorResponse::BadRequest("The webhook body is not a PayPal event.");
        return {};
    }

    // A studio's database work runs one transaction at a time, so nothing may
    // be open while PayPal is asked: the keys are read here, and the asking is
    // done once this transaction has closed. The event is counted against its
    // address first, as one PayPal hasn't vouched for, so a burst of forged
    // ones can't all get through while the first is still being asked about.
    const std::string clientIp = Auth::ResolveClientIp(req);
    TableHelpers::LoginAttempts attempts(endpointAuthHelper.GetDatabaseHelper());
    std::vector<PayPalApp> apps;
    std::optional<int64_t> attemptId;
    bool tooMany = false;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Secrets::SecretsHelperPtr secrets = endpointAuthHelper.GetSecretsHelper();
        Auth::LoginGate gate(endpointAuthHelper.GetDatabaseHelper());
        if (gate.CheckBeforePayPalWebhook(transaction, secrets, clientIp) !=
            Auth::LoginGateResult::Allow) {
            tooMany = true;
            return;
        }
        apps = ReadPayPalApps(transaction, secrets);
        if (!apps.empty() && !clientIp.empty()) {
            attemptId = attempts.RecordPendingAttempt(
                transaction, "", clientIp, DbSchema::kLoginAttemptsKindPayPalWebhook);
        }
    });
    if (tooMany) {
        LogWarning() << "event=paypal_webhook_refused reason=too_many_attempts\n";
        resp = ErrorResponse::TooManyAttempts();
        return {};
    }

    // PayPal being down, slow or too busy says nothing about the event, so it
    // isn't held against the address, which may be PayPal's own. Anything else
    // PayPal answers, such as calling forged headers malformed, still is.
    const auto dropAttempt = [&] {
        if (!attemptId.has_value()) return;
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
            attempts.RemoveAttempt(transaction, *attemptId);
        });
    };
    bool vouchedFor = false;
    try {
        vouchedFor = PayPalVouchesFor(webApp, endpointAuthHelper, apps, headers, req.body);
    } catch (const Payments::NetworkException&) {
        dropAttempt();
        throw;
    } catch (const Payments::ServerException&) {
        dropAttempt();
        throw;
    } catch (const Payments::RateLimitException&) {
        dropAttempt();
        throw;
    }
    if (!vouchedFor) {
        LogWarning() << "event=paypal_webhook_refused reason=not_verified\n";
        resp = ErrorResponse::BadRequest("The webhook signature could not be verified.");
        return {};
    }
    if (attemptId.has_value()) {
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
            attempts.MarkSucceeded(transaction, *attemptId);
        });
    }

    auto handler = webApp.GetService<PayPal::WebhookEventHandler>();
    if (handler != nullptr) {
        try {
            handler->HandleEvent(*event);
        } catch (const std::exception& e) {
            resp = ErrorResponse::InternalError(e.what());
            return {};
        }
    }
    resp.code = 200;
    return Json::Value(Json::JsonObject{{"received", Json::Value(true)}});
}

}  // namespace Endpoints
