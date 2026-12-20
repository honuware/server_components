#include "post_stripe_webhook.h"

#include <ctime>
#include <exception>
#include <optional>

#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "business_logic/payments/processor_settings_store.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/logging.h"
#include "util/stripe/stripe_webhook.h"

namespace Endpoints {

namespace {

void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        Json::Value answer = PostStripeWebhook(
            *webApp, endpointAuthHelper, req, resp, static_cast<int64_t>(std::time(nullptr)));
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
        CROW_ROUTE(webApp->GetApp(), "/api/stripe/webhook")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

Json::Value PostStripeWebhook(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    int64_t nowSeconds) {
    const std::string signature = req.get_header_value("Stripe-Signature");

    // Which of the studio's two webhook secrets (if either) signed this.
    std::optional<Payments::Mode> signedBy;
    Stripe::WebhookVerdict lastVerdict = Stripe::WebhookVerdict::MissingHeader;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Payments::ProcessorSettings settings(endpointAuthHelper.GetSecretsHelper());
        for (Payments::Mode mode : {Payments::Mode::Live, Payments::Mode::Test}) {
            Payments::ProcessorKeys keys =
                settings.GetKeys(transaction, {Payments::Processor::Stripe, mode});
            auto secret = keys.find(Payments::KeyField::StripeWebhookSecret);
            if (secret == keys.end()) continue;
            lastVerdict = Stripe::VerifyWebhookSignature(
                req.body, signature, secret->second, nowSeconds);
            if (lastVerdict == Stripe::WebhookVerdict::Valid) {
                signedBy = mode;
                return;
            }
        }
    });

    if (!signedBy.has_value()) {
        LogWarning() << "event=stripe_webhook_refused verdict=" << static_cast<int>(lastVerdict) << "\n";
        resp = ErrorResponse::BadRequest("The webhook signature could not be verified.");
        return {};
    }

    std::optional<Stripe::WebhookEvent> event = Stripe::ParseWebhookEvent(req.body);
    if (!event.has_value()) {
        resp = ErrorResponse::BadRequest("The webhook body is not a Stripe event.");
        return {};
    }
    if (event->livemode != (*signedBy == Payments::Mode::Live)) {
        LogWarning() << "event=stripe_webhook_mode_mismatch\n";
        resp = ErrorResponse::BadRequest("The event's mode does not match its signing secret.");
        return {};
    }

    auto handler = webApp.GetService<Stripe::WebhookEventHandler>();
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
