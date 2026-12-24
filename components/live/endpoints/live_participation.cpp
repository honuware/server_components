#include "endpoints/live_participation.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "business_logic/live/live_session_service.h"
#include "business_logic/live/live_settings.h"
#include "business_logic/live/participation_service.h"
#include "endpoints/live_sessions.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;
using namespace LiveRoutes;

// What a person is told about their own request.
Json::JsonObject OwnJson(const Live::ParticipantRecord& participant) {
    return {
        { "id", Json::Value(participant.id) },
        { "status", Json::Value(participant.status) },
        { "requested_at", Json::Value(participant.requestedAtUs) },
        { "invited_at", NumberOrNull(participant.invitedAtUs) },
        { "on_stage_at", NumberOrNull(participant.onStageAtUs) },
        { "closed_at", NumberOrNull(participant.closedAtUs) },
    };
}

Live::ParticipationService Service(EndpointAuthHelper& helper) {
    return Live::ParticipationService(helper.GetDatabaseHelper(), helper.GetSecretsHelper());
}

Json::Value Refusal(const Live::ParticipationResult& result, crow::response& resp) {
    switch (result.outcome) {
        case Live::ParticipationResult::Outcome::Done:
            break;
        case Live::ParticipationResult::Outcome::NotFound:
            resp = ErrorResponse::NotFound("There is no such request.");
            break;
        case Live::ParticipationResult::Outcome::Refused:
            resp = Conflict(result.message);
            break;
        case Live::ParticipationResult::Outcome::Invalid:
            resp = ErrorResponse::ValidationError(result.message, result.field);
            break;
    }
    return {};
}

// The signed-in caller, or 401 and nothing.
std::optional<Video::VideoViewer> RequireSignedIn(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return std::nullopt;
    }
    return viewer;
}

bool MayWatchSession(
    EndpointAuthHelper& helper, Transaction& transaction,
    const Video::VideoViewer& viewer, int64_t sessionId) {
    const std::optional<Live::LiveSessionRecord> session =
        Live::LiveSessionService(helper.GetDatabaseHelper()).Load(transaction, sessionId);
    return session.has_value() && Live::LiveSessionService::CanView(viewer, *session);
}

Json::Value GetOwnParticipation(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp, int64_t sessionId) {
    const std::optional<Video::VideoViewer> viewer = RequireSignedIn(helper, transaction, resp);
    if (!viewer.has_value()) {
        return {};
    }
    const Live::ParticipationService service = Service(helper);
    const std::optional<Live::ParticipantRecord> own =
        service.Find(transaction, sessionId, *viewer->personId);
    // Somebody whose permission ran out while they were on can still see how it ended.
    if (!own.has_value() && !MayWatchSession(helper, transaction, *viewer, sessionId)) {
        resp = SessionNotFound();
        return {};
    }
    Json::JsonArray others;
    if (own.has_value()) {
        for (const std::string& name : service.OthersOnStage(transaction, *own)) {
            others.push_back(Json::Value(name));
        }
    }
    const Live::LiveSettings settings(transaction, helper.GetSecretsHelper());
    return Json::Value(Json::JsonObject{
        { "participation", own.has_value() ? Json::Value(OwnJson(*own)) : Json::Value(nullptr) },
        { "others_on_stage", Json::Value(std::move(others)) },
        { "consent", Json::Value(Json::JsonObject{
            { "text", Json::Value(settings.ConsentText()) },
            { "version", Json::Value(settings.ConsentVersion()) },
            { "asks_to_confirm_adult", Json::Value(settings.AsksGuestsToConfirmAdult()) },
        }) },
    });
}

// A route in which the caller changes their own request in the body's `session_id`.
// Nothing, with the answer set, when the body is wrong.
using ChangeOwn = std::function<std::optional<Live::ParticipationResult>(
    Live::ParticipationService&, Transaction&, int64_t sessionId, int64_t personId,
    const Json::Value& body, crow::response&)>;

Handler ChangingOwn(bool needsToBeAllowedToWatch, ChangeOwn change) {
    return [needsToBeAllowedToWatch, change = std::move(change)](
               EndpointAuthHelper& helper, Transaction& transaction,
               const crow::request& req, crow::response& resp) -> Json::Value {
        const std::optional<Video::VideoViewer> viewer = RequireSignedIn(helper, transaction, resp);
        if (!viewer.has_value()) {
            return {};
        }
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body.has_value()) {
            return {};
        }
        const std::optional<int64_t> sessionId = RequiredId(*body, "session_id", resp);
        if (!sessionId.has_value()) {
            return {};
        }
        if (needsToBeAllowedToWatch
            && !MayWatchSession(helper, transaction, *viewer, *sessionId)) {
            resp = SessionNotFound();
            return {};
        }
        Live::ParticipationService service = Service(helper);
        const std::optional<Live::ParticipationResult> result =
            change(service, transaction, *sessionId, *viewer->personId, *body, resp);
        if (!result.has_value()) {
            return {};
        }
        return result->outcome == Live::ParticipationResult::Outcome::Done
            ? Json::Value(OwnJson(result->participant)) : Refusal(*result, resp);
    };
}

Json::Value ListParticipants(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp, int64_t sessionId) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    if (!Live::LiveSessionService(helper.GetDatabaseHelper()).Load(transaction, sessionId).has_value()) {
        resp = SessionNotFound();
        return {};
    }
    Json::JsonArray items;
    for (const Live::ParticipantRecord& participant : Service(helper).List(transaction, sessionId)) {
        Json::JsonObject item = OwnJson(participant);
        item["person_id"] = Json::Value(participant.personId);
        item["name"] = Json::Value(participant.name);
        item["agreed_to_recording"] = Json::Value(participant.agreedToRecording);
        item["agreed_to_being_shown"] = Json::Value(participant.agreedToBeingShown);
        item["confirmed_adult"] = Json::Value(participant.confirmedAdult);
        item["consented_at"] = NumberOrNull(participant.consentedAtUs);
        item["consent_version"] = Json::Value(participant.consentVersion);
        items.push_back(Json::Value(std::move(item)));
    }
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(std::move(items)) },
        { "stage_limit",
          Json::Value(Live::LiveSettings(transaction, helper.GetSecretsHelper()).StageLimit()) },
    });
}

using HostMove = Live::ParticipationResult (Live::ParticipationService::*)(Transaction&, int64_t);

Handler Hosting(HostMove move) {
    return [move](EndpointAuthHelper& helper, Transaction& transaction,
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
        Live::ParticipationService service = Service(helper);
        const Live::ParticipationResult result = (service.*move)(transaction, *id);
        if (result.outcome != Live::ParticipationResult::Outcome::Done) {
            return Refusal(result, resp);
        }
        return Json::Value(Json::JsonObject{
            { "id", Json::Value(result.participant.id) },
            { "status", Json::Value(result.participant.status) },
        });
    };
}

std::optional<Live::ParticipationResult> RequestToJoin(
    Live::ParticipationService& service, Transaction& transaction,
    int64_t sessionId, int64_t personId, const Json::Value& body, crow::response& resp) {
    Live::ConsentInput consent;
    if (!OptionalFlag(body, "agrees_to_recording", consent.agreesToRecording, resp)
        || !OptionalFlag(body, "agrees_to_being_shown", consent.agreesToBeingShown, resp)
        || !OptionalFlag(body, "confirms_adult", consent.confirmsAdult, resp)
        || !OptionalText(body, "consent_version", consent.version, resp)) {
        return std::nullopt;
    }
    return service.Request(transaction, sessionId, personId, consent);
}

std::optional<Live::ParticipationResult> EnterStage(
    Live::ParticipationService& service, Transaction& transaction,
    int64_t sessionId, int64_t personId, const Json::Value&, crow::response&) {
    return service.Enter(transaction, sessionId, personId);
}

std::optional<Live::ParticipationResult> LeaveSession(
    Live::ParticipationService& service, Transaction& transaction,
    int64_t sessionId, int64_t personId, const Json::Value&, crow::response&) {
    return service.Leave(transaction, sessionId, personId);
}

class LiveParticipationRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/live_participation/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t sessionId) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        WhenOpen([sessionId](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request&, crow::response& answer) {
                            return GetOwnParticipation(helper, transaction, answer, sessionId);
                        }));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_join_request")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenOpen(ChangingOwn(true, &RequestToJoin)));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_join_cancel")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, ChangingOwn(false, &LeaveSession));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_stage_enter")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenOpen(ChangingOwn(true, &EnterStage)));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_stage_leave")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, ChangingOwn(false, &LeaveSession));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_participants/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t sessionId) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        [sessionId](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request&, crow::response& answer) {
                            return ListParticipants(helper, transaction, answer, sessionId);
                        });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_participant_invite")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        Hosting(&Live::ParticipationService::Invite));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_participant_decline")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        Hosting(&Live::ParticipationService::Decline));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_participant_send_back")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        Hosting(&Live::ParticipationService::SendBack));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/live_participant_remove")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        Hosting(&Live::ParticipationService::Remove));
                });
    }
};

}  // namespace

void RegisterLiveParticipationRoutes() {
    // Made on the first call; see RegisterLiveSessionRoutes.
    static LiveParticipationRouting routing;
}

}  // namespace Endpoints
