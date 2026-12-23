#include "endpoints/video_endpoint_helper.h"

#include <exception>

#include "business_logic/auth/session.h"
#include "business_logic/video/effective_permissions_provider.h"
#include "db_schema/videos.h"
#include "sql_util/database_access/transaction_provider.h"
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

}  // namespace Endpoints::VideoRoutes
