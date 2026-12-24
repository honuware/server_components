#include "endpoints/live_sessions.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/live/live_session_service.h"
#include "business_logic/live/watch_routes_gate.h"
#include "business_logic/video/playback_resolver.h"
#include "business_logic/video/video_access_policy.h"
#include "business_logic/video/video_service.h"
#include "db_schema/live_sessions.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "util/error_response.h"

namespace Endpoints {

crow::response LiveRoutes::SessionNotFound() {
    return ErrorResponse::NotFound("There is no such live session.");
}

VideoRoutes::Handler LiveRoutes::WhenOpen(VideoRoutes::Handler handler) {
    return [handler = std::move(handler)](
               EndpointAuthHelper& helper, Transaction& transaction,
               const crow::request& req, crow::response& resp) -> Json::Value {
        const auto gate = helper.GetService<Live::WatchRoutesGate>();
        if (gate
            && !gate->IsOpen(transaction, helper.GetDatabaseHelper(), helper.GetSecretsHelper())) {
            resp = SessionNotFound();
            return {};
        }
        return handler(helper, transaction, req, resp);
    };
}

namespace {

using namespace VideoRoutes;
using namespace LiveRoutes;

Json::JsonObject SessionJson(const Live::LiveSessionRecord& session) {
    return {
        { "id", Json::Value(session.id) },
        { "title", Json::Value(session.title) },
        { "description", Json::Value(session.description) },
        { "scheduled_start_at", Json::Value(session.scheduledStartAtUs) },
        { "status", Json::Value(session.status) },
        { "visibility", Json::Value(session.visibility) },
        { "started_at", NumberOrNull(session.startedAtUs) },
        { "ended_at", NumberOrNull(session.endedAtUs) },
    };
}

// Where the session is broadcast, in the form the player and the pasted address are
// both worked out from.
Video::VideoSourceRecord BroadcastSource(const Live::LiveSessionRecord& session) {
    Video::VideoSourceRecord source;
    source.provider = session.provider;
    source.externalRef = session.broadcastId;
    return source;
}

Json::Value TextOrNull(const std::string& text) {
    return text.empty() ? Json::Value(nullptr) : Json::Value(text);
}

Json::Value ListSessions(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response&) {
    Json::JsonArray items;
    for (const Live::LiveSessionRecord& session :
         Live::LiveSessionService(helper.GetDatabaseHelper())
             .ListFor(transaction, CurrentViewer(helper, transaction))) {
        items.push_back(Json::Value(SessionJson(session)));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value GetSession(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp, int64_t sessionId) {
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    const std::optional<Live::LiveSessionRecord> session =
        Live::LiveSessionService(databaseHelper).Load(transaction, sessionId);
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!session.has_value() || !Live::LiveSessionService::CanView(viewer, *session)) {
        resp = SessionNotFound();
        return {};
    }
    Video::PlaybackDescriptor playback;
    std::optional<int64_t> recordingId;
    if (session->status == DbSchema::kLiveStatusLive) {
        playback = Video::PlaybackResolver::Resolve(BroadcastSource(*session));
    } else if (session->videoId.has_value()) {
        const std::optional<Video::VideoRecord> recording =
            Video::VideoService(databaseHelper).Load(transaction, *session->videoId);
        if (recording.has_value() && Video::VideoAccessPolicy::CanView(viewer, *recording)) {
            recordingId = recording->id;
            playback = Video::PlaybackResolver(databaseHelper).ResolveVideo(transaction, recording->id);
        }
    }
    Json::JsonObject body = SessionJson(*session);
    body["recording_video_id"] = NumberOrNull(recordingId);
    body["playback"] = Json::Value(Json::JsonObject{
        { "kind", Json::Value(playback.kind) },
        { "youtube_id", TextOrNull(playback.youtubeId) },
        { "url", TextOrNull(playback.url) },
        { "mime_type", TextOrNull(playback.mimeType) },
    });
    return Json::Value(std::move(body));
}

Json::Value ListAllSessions(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    Json::JsonArray items;
    for (const Live::LiveSessionRecord& session :
         Live::LiveSessionService(helper.GetDatabaseHelper()).ListAll(transaction)) {
        Json::JsonObject item = SessionJson(session);
        item["source_url"] =
            Json::Value(Video::PlaybackResolver::SourceAddress(BroadcastSource(session)));
        item["permission_ids"] = Json::Value(session.permissionIds);
        item["video_id"] = NumberOrNull(session.videoId);
        item["created_at"] = Json::Value(session.createdAtUs);
        item["updated_at"] = Json::Value(session.updatedAtUs);
        items.push_back(Json::Value(std::move(item)));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value Answer(const Live::LiveSessionResult& result, crow::response& resp) {
    switch (result.outcome) {
        case Live::LiveSessionResult::Outcome::Saved:
            return IdAnswer(result.id);
        case Live::LiveSessionResult::Outcome::NotFound:
            resp = SessionNotFound();
            break;
        case Live::LiveSessionResult::Outcome::Refused:
            resp = Conflict(result.message);
            break;
        case Live::LiveSessionResult::Outcome::Invalid:
            resp = ErrorResponse::ValidationError(result.message, result.field);
            break;
    }
    return {};
}

// The session in the body, or 400 and nothing. Only the shapes are checked here.
std::optional<Live::LiveSessionInput> ReadSession(const Json::Value& body, crow::response& resp) {
    Live::LiveSessionInput input;
    if (!OptionalText(body, "title", input.title, resp)
        || !OptionalText(body, "description", input.description, resp)
        || !OptionalNumber(body, "scheduled_start_at", input.scheduledStartAtUs, resp)
        || !OptionalText(body, "source_url", input.sourceUrl, resp)
        || !OptionalText(body, "visibility", input.visibility, resp)) {
        return std::nullopt;
    }
    const Json::Value* ids = nullptr;
    if (body.HasChild("permission_ids", &ids) && !ids->IsNull()) {
        bool isIdList = ids->IsArray();
        if (isIdList) {
            for (const Json::Value& id : ids->GetArray()) {
                if (!id.Is<int64_t>()) {
                    isIdList = false;
                    break;
                }
                input.permissionIds.push_back(id.Get<int64_t>());
            }
        }
        if (!isIdList) {
            resp = ErrorResponse::ValidationError(
                "permission_ids must be a list of IDs", "permission_ids");
            return std::nullopt;
        }
    }
    return input;
}

Json::Value CreateSession(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<Live::LiveSessionInput> input = ReadSession(*body, resp);
    if (!input.has_value()) {
        return {};
    }
    return Answer(
        Live::LiveSessionService(helper.GetDatabaseHelper()).Create(transaction, *input), resp);
}

// A route that changes the session with the body's `id`.
using ChangeSession = std::function<Json::Value(
    Live::LiveSessionService&, Transaction&, int64_t, const Json::Value&, crow::response&)>;

Handler Changing(ChangeSession change) {
    return [change = std::move(change)](
               EndpointAuthHelper& helper, Transaction& transaction,
               const crow::request& req, crow::response& resp) -> Json::Value {
        if (!RequireManager(helper, transaction, resp)) {
            return {};
        }
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body.has_value()) {
            return {};
        }
        const std::optional<int64_t> id = RequiredId(*body, "id", resp);
        if (!id.has_value()) {
            return {};
        }
        Live::LiveSessionService service(helper.GetDatabaseHelper());
        return change(service, transaction, *id, *body, resp);
    };
}

Json::Value UpdateSession(
    Live::LiveSessionService& service, Transaction& transaction, int64_t id,
    const Json::Value& body, crow::response& resp) {
    const std::optional<Live::LiveSessionInput> input = ReadSession(body, resp);
    return input.has_value() ? Answer(service.Update(transaction, id, *input), resp) : Json::Value();
}

Json::Value AttachRecording(
    Live::LiveSessionService& service, Transaction& transaction, int64_t id,
    const Json::Value& body, crow::response& resp) {
    const Json::Value* field = nullptr;
    std::optional<int64_t> videoId;
    // Asked for rather than assumed: leaving it out must not take the recording off.
    if (!body.HasChild("video_id", &field)) {
        resp = ErrorResponse::ValidationError("video_id is required, or null for none", "video_id");
        return {};
    }
    if (!OptionalNumber(body, "video_id", videoId, resp)) {
        return {};
    }
    return Answer(service.AttachRecording(transaction, id, videoId), resp);
}

class LiveSessionRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/live_sessions")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenOpen(&ListSessions));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t sessionId) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        WhenOpen([sessionId](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request&, crow::response& answer) {
                            return GetSession(helper, transaction, answer, sessionId);
                        }));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/manage_live_sessions")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListAllSessions);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session_create")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &CreateSession);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session_update")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, Changing(&UpdateSession));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session_start")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, Changing(
                        [](Live::LiveSessionService& service, Transaction& transaction, int64_t id,
                            const Json::Value&, crow::response& answer) {
                            return Answer(service.Start(transaction, id), answer);
                        }));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session_end")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, Changing(
                        [](Live::LiveSessionService& service, Transaction& transaction, int64_t id,
                            const Json::Value&, crow::response& answer) {
                            return Answer(service.End(transaction, id), answer);
                        }));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session_cancel")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, Changing(
                        [](Live::LiveSessionService& service, Transaction& transaction, int64_t id,
                            const Json::Value&, crow::response& answer) {
                            return Answer(service.Cancel(transaction, id), answer);
                        }));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_session_attach_recording")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, Changing(&AttachRecording));
                });
    }
};

}  // namespace

void RegisterLiveSessionRoutes() {
    // Made on the first call, not when the library loads: that is what keeps the
    // routes out of an app that never asks for them.
    static LiveSessionRouting routing;
}

}  // namespace Endpoints
