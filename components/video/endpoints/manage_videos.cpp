#include "endpoints/manage_videos.h"

#include <exception>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/auth/session.h"
#include "business_logic/images/image_helper.h"
#include "business_logic/video/playback_resolver.h"
#include "business_logic/video/share_link_service.h"
#include "business_logic/video/video_instructor_source.h"
#include "business_logic/video/video_service.h"
#include "db_schema/permissions.h"
#include "db_schema/videos.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "endpoints/request_fields.h"
#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_instructors.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/videos.h"
#include "util/error_response.h"
#include "util/secrets/secret_keys.h"
#include "util/video_address.h"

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
    // How it's filed. Each is left alone when the save doesn't name it.
    if (!OptionalIdList(body, "instructor_person_ids", input.instructorPersonIds, resp)) {
        return std::nullopt;
    }
    if (body.HasChild("category_id", &field)) {
        // Null takes the video out of its category.
        input.setsCategory = true;
        if (!field->IsNull()) {
            input.categoryId = ReadNumber(body, "category_id");
            if (!input.categoryId.has_value() || *input.categoryId < 1) {
                resp = ErrorResponse::ValidationError(
                    "category_id must be a category's ID or null", "category_id");
                return std::nullopt;
            }
        }
    }
    if (body.HasChild("tag_names", &field) && !field->IsNull()) {
        std::vector<std::string> names;
        bool isNameList = field->IsArray();
        if (isNameList) {
            for (const Json::Value& name : field->GetArray()) {
                if (!name.Is<std::string>()) {
                    isNameList = false;
                    break;
                }
                names.push_back(name.Get<std::string>());
            }
        }
        if (!isNameList) {
            resp = ErrorResponse::ValidationError("tag_names must be a list of names", "tag_names");
            return std::nullopt;
        }
        input.tagNames = std::move(names);
    }
    return input;
}

// The service, with the app's say on who can be an instructor.
Video::SaveVideoResult SaveVideo(
    EndpointAuthHelper& helper, Transaction& transaction,
    const Video::VideoInput& input, std::optional<int64_t> videoId) {
    const auto instructors = helper.GetService<Video::VideoInstructorSource>();
    Video::VideoService service(helper.GetDatabaseHelper(), instructors.get());
    return videoId.has_value()
        ? service.Update(transaction, *videoId, input)
        : service.Create(transaction, input, helper.GetSession().GetPersonId());
}

// An instructor's save of a video they're in. They may change its title,
// description, category and tags. Who can watch, the address, the status, the
// length and the instructors are a manager's: one of those is refused with a 403
// when it differs from what the video has, and kept as it is when it's left
// out, so a form that sends the whole video back works and changes nothing it
// shouldn't.
Json::Value UpdateAsInstructor(
    EndpointAuthHelper& helper, Transaction& transaction, const Json::Value& body,
    int64_t videoId, const Video::VideoRecord& current, crow::response& resp);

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

    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    std::map<int64_t, Video::VideoDetails> details =
        Video::LoadVideoDetails(transaction, databaseHelper, ids, viewer.personId);
    Json::JsonArray items;
    for (const Video::VideoRecord& video : videos) {
        Json::JsonObject item = VideoJson(video, posters);
        AddDetailsJson(item, video, details[video.id], true);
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
    return SavedJson(SaveVideo(helper, transaction, *input, std::nullopt), resp);
}

Json::Value UpdateAsInstructor(
    EndpointAuthHelper& helper, Transaction& transaction, const Json::Value& body,
    int64_t videoId, const Video::VideoRecord& current, crow::response& resp) {
    std::optional<Video::VideoInput> input = ReadVideo(body, resp);
    if (!input.has_value()) {
        return {};
    }
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    Video::VideoSourceRecord primary;
    for (const KeyValueTable& row :
         TableHelpers::VideoSources(databaseHelper).ListForVideo(transaction, videoId)) {
        const Video::VideoSourceRecord source = Video::VideoSourceFromKeyValueTable(row);
        if (source.isPrimary) {
            primary = source;
        }
    }
    const auto refuse = [&](const char* field) {
        resp = ErrorResponse::NotAuthorized(
            std::string("Only someone who manages videos can change ") + field + ".");
        return Json::Value();
    };
    const auto given = [&](const char* name) {
        const Json::Value* field = nullptr;
        return body.HasChild(name, &field);
    };

    if (!given("status")) {
        input->status = current.status;
    } else if (input->status != current.status) {
        return refuse("status");
    }
    if (!given("visibility")) {
        input->visibility = current.visibility;
    } else if (input->visibility != current.visibility) {
        return refuse("visibility");
    }
    if (!given("permission_ids")) {
        input->permissionIds = current.permissionIds;
    } else if (std::set<int64_t>(input->permissionIds.begin(), input->permissionIds.end())
        != std::set<int64_t>(current.permissionIds.begin(), current.permissionIds.end())) {
        return refuse("permission_ids");
    }
    if (!given("duration_ms")) {
        input->durationMs = current.durationMs;
    } else if (input->durationMs != current.durationMs) {
        return refuse("duration_ms");
    }
    if (!given("source_url")) {
        input->sourceUrl = Video::PlaybackResolver::SourceAddress(primary);
    } else {
        // Compared as the addresses they are, so the same video pasted in
        // another of YouTube's forms isn't a change.
        const Util::VideoAddress address = Util::ParseVideoAddress(input->sourceUrl);
        const bool isYouTube = address.kind == Util::VideoAddress::Kind::YouTube;
        const bool same = address.kind != Util::VideoAddress::Kind::Invalid
            && primary.provider == (isYouTube ? "youtube" : "file")
            && primary.externalRef == (isYouTube ? address.youtubeId : address.url);
        if (!same) {
            return refuse("source_url");
        }
    }
    if (input->instructorPersonIds.has_value()
        && *input->instructorPersonIds
            != TableHelpers::VideoInstructors(databaseHelper).ListPersonIds(transaction, videoId)) {
        return refuse("instructor_person_ids");
    }
    input->instructorPersonIds.reset();
    return SavedJson(SaveVideo(helper, transaction, *input, videoId), resp);
}

Json::Value UpdateVideo(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return {};
    }
    if (!viewer.ManagesVideos()) {
        // Anything that isn't a save of a video they teach gets the answer
        // everyone without the permission gets, whether or not the video exists.
        Json::Value body;
        try {
            body = Json::Value::FromText(req.body);
        } catch (const std::exception&) {
        }
        const std::optional<int64_t> id =
            body.HasChildren() ? ReadNumber(body, "id") : std::nullopt;
        std::optional<Video::VideoRecord> current;
        if (id.has_value()
            && TableHelpers::VideoInstructors(helper.GetDatabaseHelper())
                   .IsInstructor(transaction, *id, *viewer.personId)) {
            current = Video::VideoService(helper.GetDatabaseHelper()).Load(transaction, *id);
        }
        if (!current.has_value()) {
            resp = ErrorResponse::NotAuthorized(
                "Managing videos needs a permission you don't have.");
            return {};
        }
        return UpdateAsInstructor(helper, transaction, body, *id, *current, resp);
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
    return SavedJson(SaveVideo(helper, transaction, *input, id), resp);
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

// POST /api/video_poster/<id>/<jpeg|png>: the video's poster, as the raw image.
// The framework's own upload asks for the videos table in the admin editor;
// this one is for whoever manages videos and for an instructor of that video,
// who has neither. It takes the place of the poster the video had.
Json::Value SavePoster(
    EndpointAuthHelper& helper, Transaction& transaction, const crow::request& req,
    crow::response& resp, int64_t videoId, const std::string& imageType) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return {};
    }
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    if (!viewer.ManagesVideos()
        && !TableHelpers::VideoInstructors(databaseHelper)
                .IsInstructor(transaction, videoId, *viewer.personId)) {
        resp = ErrorResponse::NotAuthorized("Managing videos needs a permission you don't have.");
        return {};
    }
    if (!Video::VideoService(databaseHelper).Load(transaction, videoId).has_value()) {
        resp = VideoNotFound();
        return {};
    }
    if (imageType != "jpeg" && imageType != "png") {
        resp = ErrorResponse::BadRequest("A poster is a 'jpeg' or a 'png'.");
        return {};
    }
    if (req.body.empty()) {
        resp = ErrorResponse::BadRequest("No image data in request body");
        return {};
    }
    const auto secrets = helper.GetSecretsHelper();
    if (secrets) {
        const std::string maxBytes = secrets->LookupSecret(transaction, Secrets::kImageMaxUploadBytes);
        if (!maxBytes.empty() && static_cast<int64_t>(req.body.size()) > std::stoll(maxBytes)) {
            resp = ErrorResponse::BadRequest("Image exceeds maximum upload size");
            return {};
        }
    }
    Images::ImageHelper images(databaseHelper, secrets);
    Images::UploadResult uploaded;
    try {
        uploaded = images.UploadAndAssociatePhoto(transaction, DbSchema::kVideosTable,
            videoId, std::vector<char>(req.body.begin(), req.body.end()), imageType);
    } catch (const std::exception&) {
        // Bytes that aren't the image they claim to be: the sender's mistake, not the server's.
        uploaded.errorMessage = "That isn't an image the site can read.";
    }
    if (!uploaded.success) {
        resp = ErrorResponse::BadRequest(uploaded.errorMessage);
        return {};
    }
    Json::JsonObject answer;
    answer["poster_photo_id"] = Json::Value(uploaded.sourcePhoto.id);
    return Json::Value(std::move(answer));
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
        CROW_ROUTE(webApp->GetApp(), "/api/video_poster/<int>/<string>")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t videoId,
                    const std::string& imageType) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        [videoId, imageType](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request& request, crow::response& answer) {
                            return SavePoster(helper, transaction, request, answer, videoId, imageType);
                        });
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
