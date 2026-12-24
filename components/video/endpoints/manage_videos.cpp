#include "endpoints/manage_videos.h"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/auth/session.h"
#include "business_logic/video/playback_resolver.h"
#include "business_logic/video/share_link_service.h"
#include "business_logic/video/video_service.h"
#include "db_schema/permissions.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/videos.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

Json::Value IdJson(int64_t id) {
    return Json::Value(Json::JsonObject{ { "id", Json::Value(id) } });
}

// The ID at `name`, or 400 and nothing.
std::optional<int64_t> RequireId(
    const Json::Value& body, const char* name, crow::response& resp) {
    const std::optional<int64_t> id = ReadNumber(body, name);
    if (!id.has_value() || *id < 1) {
        resp = ErrorResponse::ValidationError(std::string(name) + " is required", name);
        return std::nullopt;
    }
    return id;
}

// Text at `name`: "" when it's missing or null, false when it's something else.
bool ReadText(const Json::Value& body, const char* name, std::string& out) {
    const Json::Value* field = nullptr;
    if (!body.HasChild(name, &field) || field->IsNull()) {
        return true;
    }
    if (!field->Is<std::string>()) {
        return false;
    }
    out = field->Get<std::string>();
    return true;
}

// The video in the body, or 400 and nothing. Only the shapes are checked here;
// what a video needs is VideoService's.
std::optional<Video::VideoInput> ReadVideo(const Json::Value& body, crow::response& resp) {
    Video::VideoInput input;
    const std::vector<std::pair<const char*, std::string*>> texts = {
        { "title", &input.title },
        { "description", &input.description },
        { "source_url", &input.sourceUrl },
        { "status", &input.status },
        { "visibility", &input.visibility },
    };
    for (const auto& [name, target] : texts) {
        if (!ReadText(body, name, *target)) {
            resp = ErrorResponse::ValidationError(std::string(name) + " must be text", name);
            return std::nullopt;
        }
    }
    const Json::Value* field = nullptr;
    if (body.HasChild("duration_ms", &field) && !field->IsNull()) {
        input.durationMs = ReadNumber(body, "duration_ms");
        if (!input.durationMs.has_value()) {
            resp = ErrorResponse::ValidationError(
                "duration_ms must be a whole number or null", "duration_ms");
            return std::nullopt;
        }
    }
    if (body.HasChild("permission_ids", &field) && !field->IsNull()) {
        bool isIdList = field->IsArray();
        if (isIdList) {
            for (const Json::Value& id : field->Get<Json::JsonArray>()) {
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

// The answer to a create or update.
Json::Value SavedJson(const Video::SaveVideoResult& result, crow::response& resp) {
    switch (result.outcome) {
        case Video::SaveVideoResult::Outcome::Saved:
            return IdJson(result.id);
        case Video::SaveVideoResult::Outcome::NotFound:
            resp = VideoNotFound();
            return {};
        case Video::SaveVideoResult::Outcome::Invalid:
            break;
    }
    resp = ErrorResponse::ValidationError(result.message, result.field);
    return {};
}

Json::Value ListAllVideos(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    std::vector<Video::VideoRecord> videos;
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : TableHelpers::Videos(databaseHelper).ListAll(
             transaction, TableHelpers::VideosFilter::Everything())) {
        videos.push_back(Video::VideoFromKeyValueTable(row));
        ids.push_back(videos.back().id);
    }
    // One query for each of these, however many videos there are.
    const std::map<int64_t, int64_t> posters = PosterPhotoIds(transaction, ids);
    std::map<int64_t, std::string> addresses;
    for (const KeyValueTable& row :
         TableHelpers::VideoSources(databaseHelper).ListPrimaries(transaction)) {
        const Video::VideoSourceRecord source = Video::VideoSourceFromKeyValueTable(row);
        addresses[source.videoId] = Video::PlaybackResolver::SourceAddress(source);
    }
    std::map<int64_t, Json::JsonArray> permissionIds;
    for (const KeyValueTable& row :
         TableHelpers::VideoAccessPermissions(databaseHelper).ListAll(transaction)) {
        permissionIds[std::stoll(row.at("video_id"))].push_back(
            Json::Value(static_cast<int64_t>(std::stoll(row.at("permission_id")))));
    }

    Json::JsonArray items;
    for (const Video::VideoRecord& video : videos) {
        Json::JsonObject item = VideoJson(video, posters);
        item["status"] = Json::Value(video.status);
        item["source_url"] = Json::Value(addresses[video.id]);
        item["permission_ids"] = Json::Value(permissionIds[video.id]);
        item["created_at"] = Json::Value(video.createdAtUs);
        item["updated_at"] = Json::Value(video.updatedAtUs);
        items.push_back(Json::Value(std::move(item)));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value CreateVideo(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<Video::VideoInput> input = ReadVideo(*body, resp);
    if (!input.has_value()) {
        return {};
    }
    return SavedJson(
        Video::VideoService(helper.GetDatabaseHelper())
            .Create(transaction, *input, helper.GetSession().GetPersonId()),
        resp);
}

Json::Value UpdateVideo(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequireId(*body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    const std::optional<Video::VideoInput> input = ReadVideo(*body, resp);
    if (!input.has_value()) {
        return {};
    }
    return SavedJson(
        Video::VideoService(helper.GetDatabaseHelper()).Update(transaction, *id, *input), resp);
}

Json::Value DeleteVideo(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequireId(*body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    if (!Video::VideoService(helper.GetDatabaseHelper()).Delete(transaction, *id)) {
        resp = VideoNotFound();
        return {};
    }
    return IdJson(*id);
}

Json::Value CreateShareLink(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> videoId = RequireId(*body, "video_id", resp);
    if (!videoId.has_value()) {
        return {};
    }
    // Asked for rather than assumed: leaving it out must not make a link that
    // works for ever.
    const std::optional<int64_t> days = ReadNumber(*body, "expires_in_days");
    if (!days.has_value() || *days < 0 || *days > Video::ShareLinkService::kMaxExpiresInDays) {
        resp = ErrorResponse::ValidationError(
            "expires_in_days is a number of days up to 3650, or 0 for never.", "expires_in_days");
        return {};
    }
    const std::optional<Video::CreatedShareLink> link =
        Video::ShareLinkService(helper.GetDatabaseHelper())
            .Create(transaction, *videoId, *days, helper.GetSession().GetPersonId());
    if (!link.has_value()) {
        resp = VideoNotFound();
        return {};
    }
    return Json::Value(Json::JsonObject{
        { "id", Json::Value(link->id) },
        { "token", Json::Value(link->token) },
    });
}

Json::Value RevokeShareLink(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequireId(*body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    if (!Video::ShareLinkService(helper.GetDatabaseHelper()).Revoke(transaction, *id)) {
        resp = ErrorResponse::NotFound("There is no such share link.");
        return {};
    }
    return IdJson(*id);
}

Json::Value ListShareLinks(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp, int64_t videoId) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    if (TableHelpers::Videos(databaseHelper).GetVideo(transaction, videoId).empty()) {
        resp = VideoNotFound();
        return {};
    }
    Json::JsonArray items;
    for (const Video::ShareLinkRecord& link :
         Video::ShareLinkService(databaseHelper).List(transaction, videoId)) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(link.id) },
            { "video_id", Json::Value(link.videoId) },
            { "expires_at", NumberOrNull(link.expiresAtUs) },
            { "revoked_at", NumberOrNull(link.revokedAtUs) },
            { "created_by_person_id", Json::Value(link.createdByPersonId) },
            { "created_at", Json::Value(link.createdAtUs) },
        }));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

class ManageVideosRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/manage_videos")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListAllVideos);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_create")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &CreateVideo);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_update")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &UpdateVideo);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_delete")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &DeleteVideo);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_share_link_create")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &CreateShareLink);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_share_link_revoke")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &RevokeShareLink);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_share_links/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t videoId) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        [videoId](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request&, crow::response& answer) {
                            return ListShareLinks(helper, transaction, answer, videoId);
                        });
                });
        webApp->AddChoiceRule(DbSchema::kPermissionsTable,
            [](EndpointAuthHelper& helper, Transaction& transaction) {
                return CurrentViewer(helper, transaction).ManagesVideos();
            });
    }
};

}  // namespace

void RegisterManageVideosRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static ManageVideosRouting routing;
}

}  // namespace Endpoints
