#include "get_payment_config.h"

#include <exception>

#include "business_logic/tenancy/tenant_header.h"
#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "business_logic/payments/processor_settings_store.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

void HandleGet(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        Json::Value config = GetPaymentConfig(*webApp, endpointAuthHelper, req, resp);
        if (resp.code == 200) {
            // Revalidated every time; each studio's answer is its own (control
            // mode picks the site from this header).
            resp.set_header("Cache-Control", "no-cache");
            resp.set_header("Vary", Tenancy::kSiteVary);
            resp.set_header("Content-Type", "application/json");
            resp.write(config.ToString());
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
        CROW_ROUTE(webApp->GetApp(), "/api/payment_config")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

Json::Value GetPaymentConfig(
    WebApp&,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request&,
    crow::response& resp) {
    Json::Value config;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        Payments::ProcessorSettings settings(endpointAuthHelper.GetSecretsHelper());
        config = settings.GetPublicConfig(transaction);
    });
    resp.code = 200;
    return config;
}

}  // namespace Endpoints
