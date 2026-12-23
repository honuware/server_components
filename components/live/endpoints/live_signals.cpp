#include "endpoints/live_signals.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/auth/proxy_trust.h"
#include "business_logic/live/connection_settings.h"
#include "business_logic/live/guest_view_key.h"
#include "business_logic/live/live_signal_service.h"
#include "db_schema/live_signals.h"
#include "endpoints/csrf_guard.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/live_participants.h"
#include "util/error_response.h"
#include "util/thread_pool.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

constexpr const char* kViewSignalRoute = "/api/live_view_signal";

// The one answer for everybody the mailbox isn't for, whatever the reason.
crow::response NothingHere() {
    return ErrorResponse::NotFound("There is no such connection.");
}

Json::Value SignalsJson(const std::vector<Live::SignalRecord>& signals) {
    Json::JsonArray items;
    for (const Live::SignalRecord& signal : signals) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(signal.id) },
            { "participant_id", Json::Value(signal.participantId) },
            { "from", Json::Value(signal.sender) },
            { "kind", Json::Value(signal.kind) },
            { "body", Json::Value(signal.body) },
            { "created_at", Json::Value(signal.createdAtUs) },
        }));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value Found(
    const std::optional<std::vector<Live::SignalRecord>>& signals, crow::response& resp) {
    if (!signals.has_value()) {
        resp = NothingHere();
        return {};
    }
    return SignalsJson(*signals);
}

Json::Value Sent(const Live::SendSignalResult& result, crow::response& resp) {
    switch (result.outcome) {
        case Live::SendSignalResult::Outcome::Sent:
            return IdAnswer(result.id);
        case Live::SendSignalResult::Outcome::NotFound:
            resp = NothingHere();
            break;
        case Live::SendSignalResult::Outcome::TooMany:
            resp = ErrorResponse::TooManyAttempts("Too many messages. Try again in a minute.");
            break;
        case Live::SendSignalResult::Outcome::Invalid:
            resp = ErrorResponse::ValidationError(result.message, result.field);
            break;
    }
    return {};
}

std::optional<int64_t> ReadAfter(const crow::request& req, crow::response& resp) {
    const std::optional<int64_t> after = QueryNumber(req, "after", 0);
    if (!after.has_value()) {
        resp = ErrorResponse::ValidationError("after is a message's ID, or 0", "after");
    }
    return after;
}

Json::Value IceServersJson(
    EndpointAuthHelper& helper, Transaction& transaction, const std::string& who) {
    Json::JsonArray servers;
    for (const Live::IceServer& server :
         Live::IceServersFor(transaction, helper.GetSecretsHelper(), who)) {
        Json::JsonObject item = {
            { "urls", Json::Value(Json::JsonArray{ Json::Value(server.url) }) } };
        if (!server.username.empty()) {
            item["username"] = Json::Value(server.username);
            item["credential"] = Json::Value(server.credential);
        }
        servers.push_back(Json::Value(std::move(item)));
    }
    return Json::Value(Json::JsonObject{ { "ice_servers", Json::Value(std::move(servers)) } });
}

// ---- the guest and the host ----

Json::Value SendSignal(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = NothingHere();
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    std::string as;
    std::string to;
    std::string kind;
    std::string text;
    if (!OptionalText(*body, "as", as, resp) || !OptionalText(*body, "to", to, resp)
        || !OptionalText(*body, "kind", kind, resp) || !OptionalText(*body, "body", text, resp)) {
        return {};
    }
    Live::LiveSignalService service(helper.GetDatabaseHelper());
    std::optional<int64_t> participantId;
    if (as == DbSchema::kSignalPartyGuest) {
        const std::optional<int64_t> sessionId = RequiredId(*body, "session_id", resp);
        if (!sessionId.has_value()) {
            return {};
        }
        // Their own place, found by who they are: the body has no say in whose.
        const std::optional<Live::ParticipantRecord> guest =
            service.FindGuest(transaction, *sessionId, *viewer.personId);
        if (guest.has_value()) {
            participantId = guest->id;
        }
    } else if (as == DbSchema::kSignalPartyHost) {
        if (viewer.ManagesVideos()) {
            participantId = RequiredId(*body, "participant_id", resp);
            if (!participantId.has_value()) {
                return {};
            }
            to = DbSchema::kSignalPartyGuest;
        }
    } else {
        resp = ErrorResponse::ValidationError("as is guest or host", "as");
        return {};
    }
    if (!participantId.has_value()) {
        resp = NothingHere();
        return {};
    }
    return Sent(service.Send(transaction, *participantId, as, to, kind, text), resp);
}

Json::Value ReadSignals(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = NothingHere();
        return {};
    }
    const std::optional<int64_t> after = ReadAfter(req, resp);
    if (!after.has_value()) {
        return {};
    }
    const std::optional<int64_t> sessionId = QueryNumber(req, "session_id", 0);
    if (!sessionId.has_value() || *sessionId == 0) {
        resp = ErrorResponse::ValidationError("session_id is required", "session_id");
        return {};
    }
    const char* as = req.url_params.get("as");
    Live::LiveSignalService service(helper.GetDatabaseHelper());
    if (as != nullptr && as == DbSchema::kSignalPartyGuest) {
        const std::optional<Live::ParticipantRecord> guest =
            service.FindGuest(transaction, *sessionId, *viewer.personId);
        return Found(guest.has_value()
            ? service.ReadForGuest(transaction, guest->id, *after) : std::nullopt, resp);
    }
    if (as != nullptr && as == DbSchema::kSignalPartyHost) {
        return Found(viewer.ManagesVideos()
            ? service.ReadForHost(transaction, *sessionId, *after) : std::nullopt, resp);
    }
    resp = ErrorResponse::ValidationError("as is guest or host", "as");
    return {};
}

Json::Value GetConnectionSettings(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (viewer.personId.has_value()) {
        const KeyValueTable guest = TableHelpers::LiveParticipants(helper.GetDatabaseHelper())
            .FindWithAHost(transaction, *viewer.personId);
        if (!guest.empty()) {
            return IceServersJson(helper, transaction, "guest-" + guest.at("id"));
        }
        if (viewer.ManagesVideos()) {
            return IceServersJson(helper, transaction, "host");
        }
    }
    resp = NothingHere();
    return {};
}

// ---- the guest's view ----

Json::Value CreateGuestViewKey(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> participantId = RequiredId(*body, "participant_id", resp);
    if (!participantId.has_value()) {
        return {};
    }
    const std::optional<std::string> key = Live::GuestViewKeys(helper.GetDatabaseHelper())
        .Create(transaction, *participantId, helper.GetSession().GetPersonId());
    if (!key.has_value()) {
        resp = NothingHere();
        return {};
    }
    return Json::Value(Json::JsonObject{ { "key", Json::Value(*key) } });
}

// The guest the request's key opens, or 404 (429 for somebody making keys up) and
// nothing.
std::optional<int64_t> GuestOfKey(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    const std::string key = req.get_header_value(kGuestViewKeyHeader);
    const Live::GuestViewKeys keys(databaseHelper);
    const Live::GuestViewKeys::Lookup lookup = keys.Find(transaction, key);
    if (lookup.participantId.has_value()) {
        return lookup.participantId;
    }
    resp = NothingHere();
    if (lookup.isKnown || key.empty()) {
        return std::nullopt;
    }
    const std::string ip = Auth::ResolveClientIp(req);
    if (!keys.AllowsUnknownFrom(transaction, ip)) {
        resp = ErrorResponse::TooManyAttempts();
        return std::nullopt;
    }
    // Recorded after the answer, and last: nothing here may use the database once a
    // queued task might.
    ThreadPool::GetInstance().Queue(
        [provider = helper.GetTransactionProvider(), databaseHelper, ip]() {
            try {
                provider->RunInTransaction([&](Transaction& queued) {
                    Live::GuestViewKeys(databaseHelper).RecordUnknown(queued, ip);
                });
            } catch (...) {
                // One attempt not counted; the worker goes on.
            }
        });
    return std::nullopt;
}

Json::Value SendViewSignal(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<int64_t> participantId = GuestOfKey(helper, transaction, req, resp);
    if (!participantId.has_value()) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    std::string kind;
    std::string text;
    if (!OptionalText(*body, "kind", kind, resp) || !OptionalText(*body, "body", text, resp)) {
        return {};
    }
    return Sent(
        Live::LiveSignalService(helper.GetDatabaseHelper()).Send(
            transaction, *participantId, DbSchema::kSignalPartyView, DbSchema::kSignalPartyGuest,
            kind, text),
        resp);
}

Json::Value ReadViewSignals(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<int64_t> participantId = GuestOfKey(helper, transaction, req, resp);
    if (!participantId.has_value()) {
        return {};
    }
    const std::optional<int64_t> after = ReadAfter(req, resp);
    if (!after.has_value()) {
        return {};
    }
    return Found(Live::LiveSignalService(helper.GetDatabaseHelper())
        .ReadForView(transaction, *participantId, *after), resp);
}

Json::Value GetViewConnectionSettings(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<int64_t> participantId = GuestOfKey(helper, transaction, req, resp);
    if (!participantId.has_value()) {
        return {};
    }
    return IceServersJson(helper, transaction, "view-" + std::to_string(*participantId));
}

class LiveSignalRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/live_signal")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SendSignal);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_signals")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ReadSignals);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_connection_settings")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &GetConnectionSettings);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_guest_view_key_create")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &CreateGuestViewKey);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_view_signal")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Ignores, &SendViewSignal);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_view_signals")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Ignores, &ReadViewSignals);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_view_connection_settings")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Ignores, &GetViewConnectionSettings);
                });
        // The view has no sign-in and so no CSRF cookie. Nothing is lost: the route
        // acts on nobody's session, only on the key in its header.
        webApp->GetApp().get_middleware<CsrfGuard>().AllowWithoutToken(kViewSignalRoute);
    }
};

}  // namespace

void RegisterLiveSignalRoutes() {
    // Made on the first call; see RegisterLiveSessionRoutes.
    static LiveSignalRouting routing;
}

}  // namespace Endpoints
