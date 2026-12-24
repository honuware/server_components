#include "endpoints/video_endpoint_helper.h"

#include <exception>
#include <utility>

#include "business_logic/auth/session.h"
#include "business_logic/video/effective_permissions_provider.h"
#include "business_logic/video/watch_routes_gate.h"
#include "endpoints/request_fields.h"
#include "db_schema/videos.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/video_instructors.h"
#include "util/error_response.h"
#include "util/types.h"

namespace Endpoints::VideoRoutes {

void Handle(
    WebApp* webApp, const crow::request& req, crow::response& resp,
    SessionUse sessionUse, const Handler& handler) {
    try {
        EndpointAuthHelper helper(*webApp, req, resp);
        if (sessionUse == SessionUse::Reads) {
            helper.Initialize();
        } else {
            helper.InitializeTenantOnly();
        }
        Json::Value body;
        helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
            body = handler(helper, transaction, req, resp);
        });
        if (resp.code == 200) {
            resp.set_header("Content-Type", "application/json");
            resp.write(body.ToString());
        }
    } catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.set_header("Cache-Control", "private, no-store");
    resp.end();
}

Video::VideoViewer CurrentViewer(EndpointAuthHelper& helper, Transaction& transaction) {
    Auth::Session& session = helper.GetSession();
    if (!session.IsLoggedIn()) {
        return {};
    }
    bool isAdmin = false;
    try {
        isAdmin = session.IsAdmin(transaction);
    } catch (const std::exception&) {
        // An app that never made the admin role has no admins.
    }
    const Video::RolePermissionsProvider rolePermissions;
    const auto appProvider = helper.GetService<Video::EffectivePermissionsProvider>();
    const Video::EffectivePermissionsProvider* provider = &rolePermissions;
    if (appProvider) {
        provider = appProvider.get();
    }
    return Video::MakeSignedInViewer(
        transaction, helper.GetDatabaseHelper(), *provider, session.GetPersonId(), isAdmin);
}

bool RequireManager(EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return false;
    }
    if (!viewer.ManagesVideos()) {
        resp = ErrorResponse::NotAuthorized("Managing videos needs a permission you don't have.");
        return false;
    }
    return true;
}

namespace {

// 401 signed out; otherwise the caller, who may or may not manage videos.
std::optional<Video::VideoViewer> SignedInViewer(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp) {
    Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return std::nullopt;
    }
    return viewer;
}

bool RefuseAsNotAManager(crow::response& resp) {
    resp = ErrorResponse::NotAuthorized("Managing videos needs a permission you don't have.");
    return false;
}

}  // namespace

bool RequireManagerOrInstructor(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp) {
    const std::optional<Video::VideoViewer> viewer = SignedInViewer(helper, transaction, resp);
    if (!viewer.has_value()) {
        return false;
    }
    return viewer->ManagesVideos()
        || TableHelpers::VideoInstructors(helper.GetDatabaseHelper())
               .TeachesAny(transaction, *viewer->personId)
        || RefuseAsNotAManager(resp);
}

bool RequireManagerOrInstructorOf(
    EndpointAuthHelper& helper, Transaction& transaction, const crow::request& req,
    const char* idField, crow::response& resp) {
    const std::optional<Video::VideoViewer> viewer = SignedInViewer(helper, transaction, resp);
    if (!viewer.has_value()) {
        return false;
    }
    if (viewer->ManagesVideos()) {
        return true;
    }
    std::optional<int64_t> videoId;
    try {
        const Json::Value body = Json::Value::FromText(req.body);
        if (body.HasChildren()) {
            videoId = ReadNumber(body, idField);
        }
    } catch (const std::exception&) {
        // Not a body that names a video.
    }
    return (videoId.has_value()
            && TableHelpers::VideoInstructors(helper.GetDatabaseHelper())
                   .IsInstructor(transaction, *videoId, *viewer->personId))
        || RefuseAsNotAManager(resp);
}

crow::response VideoNotFound() {
    return ErrorResponse::NotFound("There is no such video.");
}

std::optional<Json::Value> ReadBody(const crow::request& req, crow::response& resp) {
    try {
        Json::Value body = Json::Value::FromText(req.body);
        if (body.HasChildren()) {
            return body;
        }
    } catch (const std::exception&) {
        // Answered below, with what a body that isn't an object gets.
    }
    resp = ErrorResponse::BadRequest("Send a JSON object.");
    return std::nullopt;
}

std::optional<int64_t> ReadNumber(const Json::Value& body, std::string_view name) {
    const Json::Value* field = nullptr;
    if (!body.HasChild(name, &field) || !field->Is<int64_t>()) {
        return std::nullopt;
    }
    return field->Get<int64_t>();
}

std::map<int64_t, int64_t> PosterPhotoIds(
    Transaction& transaction, const std::vector<int64_t>& videoIds) {
    std::map<int64_t, int64_t> posters;
    if (videoIds.empty()) {
        return posters;
    }
    std::string ids;
    for (int64_t id : videoIds) {
        ids += (ids.empty() ? "" : ",") + StringFromInt(id);
    }
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT table_item_id, source_photo_id FROM table_item_photos "
             "WHERE table_name = $1 AND table_item_id = ANY($2::bigint[])",
             std::string(DbSchema::kVideosTable), "{" + ids + "}")) {
        posters[std::stoll(row.at("table_item_id"))] = std::stoll(row.at("source_photo_id"));
    }
    return posters;
}

Json::Value NumberOrNull(const std::optional<int64_t>& number) {
    return number.has_value() ? Json::Value(*number) : Json::Value(nullptr);
}

Json::JsonObject VideoJson(
    const Video::VideoRecord& video, const std::map<int64_t, int64_t>& posterPhotoIds) {
    const auto poster = posterPhotoIds.find(video.id);
    return {
        { "id", Json::Value(video.id) },
        { "title", Json::Value(video.title) },
        { "description", Json::Value(video.description) },
        { "duration_ms", NumberOrNull(video.durationMs) },
        { "poster_photo_id",
          poster == posterPhotoIds.end() ? Json::Value(nullptr) : Json::Value(poster->second) },
        { "visibility", Json::Value(video.visibility) },
    };
}

Handler WhenVideosOpen(Handler handler) {
    return [handler = std::move(handler)](
               EndpointAuthHelper& helper, Transaction& transaction,
               const crow::request& req, crow::response& resp) -> Json::Value {
        const auto gate = helper.GetService<Video::WatchRoutesGate>();
        if (gate
            && !gate->IsOpen(transaction, helper.GetDatabaseHelper(), helper.GetSecretsHelper())) {
            resp = VideoNotFound();
            return {};
        }
        return handler(helper, transaction, req, resp);
    };
}

TableHelpers::VideosFilter ViewerFilter(const Video::VideoViewer& viewer) {
    return TableHelpers::VideosFilter::ForViewer(
        viewer.personId, viewer.ManagesVideos(),
        { viewer.permissionIds.begin(), viewer.permissionIds.end() });
}

Video::VideoLibrarySettings LibrarySettings(EndpointAuthHelper& helper, Transaction& transaction) {
    const auto source = helper.GetService<Video::VideoLibrarySettingsSource>();
    return source
        ? source->Read(transaction, helper.GetDatabaseHelper(), helper.GetSecretsHelper())
        : Video::VideoLibrarySettings();
}

void AddDetailsJson(
    Json::JsonObject& item, const Video::VideoRecord& video,
    const Video::VideoDetails& details, bool signedIn) {
    Json::JsonArray instructors;
    for (const Video::NamedId& instructor : details.instructors) {
        instructors.push_back(Json::Value(Json::JsonObject{
            { "person_id", Json::Value(instructor.id) },
            { "name", Json::Value(instructor.name) },
        }));
    }
    Json::JsonArray tags;
    for (const Video::NamedId& tag : details.tags) {
        tags.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(tag.id) }, { "name", Json::Value(tag.name) } }));
    }
    item["instructors"] = Json::Value(std::move(instructors));
    item["category"] = details.category.has_value()
        ? Json::Value(Json::JsonObject{
              { "id", Json::Value(details.category->id) },
              { "name", Json::Value(details.category->name) } })
        : Json::Value(nullptr);
    item["tags"] = Json::Value(std::move(tags));
    item["added_at"] = NumberOrNull(video.addedAtUs);
    if (signedIn) {
        item["saved"] = Json::Value(details.saved);
        item["finished"] = Json::Value(details.finished);
        item["position_ms"] = Json::Value(details.positionMs);
    }
}

Json::JsonArray VideosJson(
    Transaction& transaction, DatabaseHelper databaseHelper,
    const std::vector<Video::VideoRecord>& videos, const Video::VideoViewer& viewer) {
    std::vector<int64_t> ids;
    for (const Video::VideoRecord& video : videos) {
        ids.push_back(video.id);
    }
    const std::map<int64_t, int64_t> posters = PosterPhotoIds(transaction, ids);
    std::map<int64_t, Video::VideoDetails> details =
        Video::LoadVideoDetails(transaction, databaseHelper, ids, viewer.personId);
    Json::JsonArray items;
    for (const Video::VideoRecord& video : videos) {
        Json::JsonObject item = VideoJson(video, posters);
        AddDetailsJson(item, video, details[video.id], viewer.personId.has_value());
        items.push_back(Json::Value(std::move(item)));
    }
    return items;
}

Json::Value ChangeAnswer(
    const Video::LibraryChange& change, const std::string& notFound, crow::response& resp) {
    switch (change.outcome) {
        case Video::LibraryChange::Outcome::Done:
            return IdAnswer(change.id);
        case Video::LibraryChange::Outcome::NotFound:
            resp = ErrorResponse::NotFound(notFound);
            break;
        case Video::LibraryChange::Outcome::Invalid:
            resp = ErrorResponse::ValidationError(change.message, change.field);
            break;
        case Video::LibraryChange::Outcome::Conflict:
            resp = Conflict(change.message);
            break;
    }
    return {};
}

bool OptionalIdList(
    const Json::Value& body, const std::string& name,
    std::optional<std::vector<int64_t>>& out, crow::response& resp) {
    const Json::Value* field = nullptr;
    if (!body.HasChild(name, &field) || field->IsNull()) {
        return true;
    }
    std::vector<int64_t> ids;
    bool isIdList = field->IsArray();
    if (isIdList) {
        for (const Json::Value& id : field->GetArray()) {
            if (!id.Is<int64_t>() || id.Get<int64_t>() < 1) {
                isIdList = false;
                break;
            }
            ids.push_back(id.Get<int64_t>());
        }
    }
    if (!isIdList) {
        resp = ErrorResponse::ValidationError(name + " must be a list of IDs", name);
        return false;
    }
    out = std::move(ids);
    return true;
}

}  // namespace Endpoints::VideoRoutes
