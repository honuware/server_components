#include "endpoints/admin_cleanup_live_signals.h"

#include <optional>
#include <string_view>

#include "business_logic/live/live_signal_service.h"
#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/scheduled_job_handler.h"
#include "endpoints/web_app.h"

namespace Endpoints {

namespace {

constexpr std::string_view kJobCleanupLiveSignals = "cleanup_live_signals";

std::optional<Json::Value> RunLiveJob(
    Transaction& transaction, DatabaseHelper databaseHelper, Secrets::SecretsHelper&,
    const ::Mail::MailHelperPtr&, std::string_view jobName) {
    if (jobName != kJobCleanupLiveSignals) {
        return std::nullopt;
    }
    return Json::Value(Json::JsonObject{
        { "live_signals_deleted",
          Json::Value(Live::LiveSignalService(databaseHelper).DeleteOld(transaction)) },
    });
}

Json::Value PostCleanupLiveSignals(
    EndpointAuthHelper& helper, const crow::request&, crow::response& resp) {
    return PostScheduledJob(helper, resp, kJobCleanupLiveSignals, &RunLiveJob);
}

class LiveCleanupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/admin/cleanup_live_signals")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleScheduledJobPost(webApp, req, resp, &PostCleanupLiveSignals);
                });
    }
};

}  // namespace

void RegisterLiveCleanupRoute() {
    // Made on the first call; see RegisterLiveSessionRoutes.
    static LiveCleanupRouting routing;
}

}  // namespace Endpoints
