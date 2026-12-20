#include "post_paypal_webhook.h"

#include <exception>
#include <optional>

#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "business_logic/payments/processor_settings_store.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/http/http_client.h"
#include "util/logging.h"
#include "util/paypal/paypal_client.h"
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

    Http::HttpClientPtr http = webApp.GetService<Http::HttpClient>();
    if (http == nullptr) {
        http = Http::MakeHttpClient();
    }

    // Which of the studio's two PayPal apps (if either) PayPal says sent this.
    bool verified = false;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Payments::ProcessorSettings settings(endpointAuthHelper.GetSecretsHelper());
        for (Payments::Mode mode : {Payments::Mode::Live, Payments::Mode::Test}) {
            Payments::ProcessorKeys keys = settings.GetKeys(transaction, {Payments::Processor::PayPal, mode});
            auto clientId = keys.find(Payments::KeyField::PayPalClientId);
            auto clientSecret = keys.find(Payments::KeyField::PayPalClientSecret);
            auto webhookId = keys.find(Payments::KeyField::PayPalWebhookId);
            if (clientId == keys.end() || clientSecret == keys.end() || webhookId == keys.end() ||
                clientId->second.empty() || clientSecret->second.empty() || webhookId->second.empty()) {
                continue;
            }
            Payments::ProcessorClientPtr client =
                PayPal::MakePayPalClient(http, clientId->second, clientSecret->second, mode);
            try {
                if (PayPal::AsPayPalExtras(client)->VerifyWebhook(headers, req.body, webhookId->second)) {
                    verified = true;
                    return;
                }
            } catch (const Payments::AuthenticationException&) {
                // These keys are wrong: the other app may be the right one.
                continue;
            }
        }
    });

    if (!verified) {
        LogWarning() << "event=paypal_webhook_refused reason=not_verified\n";
        resp = ErrorResponse::BadRequest("The webhook signature could not be verified.");
        return {};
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
