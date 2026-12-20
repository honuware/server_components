#include "post_authorize_net_webhook.h"

#include <exception>
#include <optional>

#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "business_logic/payments/processor_settings_store.h"
#include "sql_util/database_access/transaction.h"
#include "util/authorize_net/authorize_net_webhook.h"
#include "util/error_response.h"
#include "util/logging.h"

namespace Endpoints {

namespace {

void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        Json::Value answer = PostAuthorizeNetWebhook(*webApp, endpointAuthHelper, req, resp);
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
        CROW_ROUTE(webApp->GetApp(), "/api/authorize_net/webhook")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePost(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

Json::Value PostAuthorizeNetWebhook(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    const std::string signature = req.get_header_value(std::string(AuthorizeNet::kSignatureHeader));

    bool verified = false;
    AuthorizeNet::WebhookVerdict lastVerdict = AuthorizeNet::WebhookVerdict::MissingHeader;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Payments::ProcessorSettings settings(endpointAuthHelper.GetSecretsHelper());
        for (Payments::Mode mode : {Payments::Mode::Live, Payments::Mode::Test}) {
            Payments::ProcessorKeys keys =
                settings.GetKeys(transaction, {Payments::Processor::AuthorizeNet, mode});
            auto key = keys.find(Payments::KeyField::AuthorizeNetSignatureKey);
            if (key == keys.end()) continue;
            lastVerdict = AuthorizeNet::VerifyWebhookSignature(req.body, signature, key->second);
            if (lastVerdict == AuthorizeNet::WebhookVerdict::Valid) {
                verified = true;
                return;
            }
        }
    });

    if (!verified) {
        LogWarning() << "event=authorize_net_webhook_refused verdict=" << static_cast<int>(lastVerdict) << "\n";
        resp = ErrorResponse::BadRequest("The webhook signature could not be verified.");
        return {};
    }

    std::optional<AuthorizeNet::WebhookEvent> event = AuthorizeNet::ParseWebhookEvent(req.body);
    if (!event.has_value()) {
        resp = ErrorResponse::BadRequest("The webhook body is not an Authorize.Net notification.");
        return {};
    }

    auto handler = webApp.GetService<AuthorizeNet::WebhookEventHandler>();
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
