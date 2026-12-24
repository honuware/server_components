#include "endpoints/video_library.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/video/video_library_query.h"
#include "business_logic/video/video_watch_service.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

constexpr int64_t kDefaultPageSize = 20;
constexpr int64_t kMaxPageSize = 100;
constexpr int64_t kMaxPage = 1000000;
constexpr int64_t kDefaultSuggestions = 20;

std::string Param(const crow::request& req, const char* name) {
    const char* given = req.url_params.get(name);
    return given == nullptr ? std::string() : std::string(given);
}

bool Refuse(const Video::LibraryProblem& problem, crow::response& resp) {
    if (problem.Ok()) {
        return false;
    }
    resp = ErrorResponse::ValidationError(problem.message, problem.field);
    return true;
}

// A number in the address, or nothing when it isn't given. False, and 400
// naming it, when it isn't a whole number.
bool OptionalQueryNumber(
    const crow::request& req, const char* name, std::optional<int64_t>& out,
    crow::response& resp) {
    if (req.url_params.get(name) == nullptr) {
        return true;
    }
    out = QueryNumber(req, name, 0);
    if (!out.has_value()) {
        resp = ErrorResponse::ValidationError(std::string(name) + " must be a whole number", name);
        return false;
    }
    return true;
}

// The stack, the opened groups, the date and the search, or 400 and nothing.
std::optional<Video::LibraryRequest> ReadRequest(const crow::request& req, crow::response& resp) {
    Video::LibraryRequest request;
    if (Refuse(Video::ParseStack(Param(req, "stack"), request.levels), resp)
        || Refuse(Video::ParseOpenGroups(Param(req, "open"), request.open), resp)
        || !OptionalQueryNumber(req, "year", request.year, resp)
        || !OptionalQueryNumber(req, "month", request.month, resp)
        || !OptionalQueryNumber(req, "day", request.day, resp)) {
        return std::nullopt;
    }
    request.search = Param(req, "search");
    return request;
}

Video::VideoLibraryQuery QueryFor(
    EndpointAuthHelper& helper, Transaction& transaction, const Video::VideoViewer& viewer) {
    return Video::VideoLibraryQuery(
        helper.GetDatabaseHelper(), ViewerFilter(viewer), LibrarySettings(helper, transaction));
}

Json::JsonArray GroupsJson(const std::vector<Video::LibraryGroup>& groups) {
    Json::JsonArray items;
    for (const Video::LibraryGroup& group : groups) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(group.id) },
            { "name", Json::Value(group.name) },
            { "count", Json::Value(group.videoCount) },
        }));
    }
    return items;
}

Json::Value Groups(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Video::LibraryRequest> request = ReadRequest(req, resp);
    if (!request.has_value()) {
        return {};
    }
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const Video::LibraryGroups groups =
        QueryFor(helper, transaction, viewer).Groups(transaction, *request);
    if (Refuse(groups.problem, resp)) {
        return {};
    }
    return Json::Value(Json::JsonObject{
        { "kind", Json::Value(groups.kind) },
        { "groups", Json::Value(GroupsJson(groups.groups)) },
    });
}

Json::Value Videos(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Video::LibraryRequest> request = ReadRequest(req, resp);
    if (!request.has_value()) {
        return {};
    }
    const std::optional<int64_t> page = QueryNumber(req, "page", 1);
    const std::optional<int64_t> pageSize = QueryNumber(req, "page_size", kDefaultPageSize);
    const bool pageIsGood = page.has_value() && *page >= 1 && *page <= kMaxPage;
    if (!pageIsGood || !pageSize.has_value() || *pageSize < 1 || *pageSize > kMaxPageSize) {
        resp = ErrorResponse::ValidationError(
            "page starts at 1, and page_size is 1 to 100.", pageIsGood ? "page_size" : "page");
        return {};
    }
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const Video::LibraryPage found =
        QueryFor(helper, transaction, viewer).Videos(transaction, *request, *page, *pageSize);
    if (Refuse(found.problem, resp)) {
        return {};
    }
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(
              VideosJson(transaction, helper.GetDatabaseHelper(), found.videos, viewer)) },
        { "total", Json::Value(found.total) },
    });
}

Json::Value Suggestions(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Video::LibraryRequest> request = ReadRequest(req, resp);
    if (!request.has_value()) {
        return {};
    }
    const std::optional<Video::LevelKind> kind = Video::GroupingKindFromName(Param(req, "kind"));
    if (!kind.has_value()) {
        resp = ErrorResponse::ValidationError("kind is instructor, category or tag.", "kind");
        return {};
    }
    const std::optional<int64_t> limit = QueryNumber(req, "limit", kDefaultSuggestions);
    if (!limit.has_value() || *limit < 1 || *limit > Video::VideoLibraryQuery::kMaxSuggestions) {
        resp = ErrorResponse::ValidationError("limit is 1 to 50.", "limit");
        return {};
    }
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const Video::LibrarySuggestions found = QueryFor(helper, transaction, viewer)
        .Suggestions(transaction, *request, *kind, Param(req, "text"), *limit);
    if (Refuse(found.problem, resp)) {
        return {};
    }
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(GroupsJson(found.items)) },
        { "total", Json::Value(found.total) },
    });
}

Json::Value ContinueWatching(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response&) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    const std::vector<Video::VideoRecord> videos =
        Video::VideoWatchService(databaseHelper, ViewerFilter(viewer))
            .ContinueWatching(transaction, kDefaultPageSize);
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(VideosJson(transaction, databaseHelper, videos, viewer)) } });
}

Json::Value Next(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    std::optional<int64_t> videoId;
    std::optional<int64_t> tagId;
    if (!OptionalQueryNumber(req, "video_id", videoId, resp)
        || !OptionalQueryNumber(req, "tag_id", tagId, resp)) {
        return {};
    }
    if (!videoId.has_value()) {
        resp = ErrorResponse::ValidationError("video_id is required", "video_id");
        return {};
    }
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    const std::optional<std::vector<Video::NextVideo>> next =
        Video::VideoWatchService(databaseHelper, ViewerFilter(viewer))
            .Next(transaction, *videoId, tagId);
    if (!next.has_value()) {
        resp = VideoNotFound();
        return {};
    }
    // One read of the details for all of them.
    std::vector<Video::VideoRecord> videos;
    for (const Video::NextVideo& item : *next) {
        if (item.video.has_value()) {
            videos.push_back(*item.video);
        }
    }
    const Json::JsonArray videosJson = VideosJson(transaction, databaseHelper, videos, viewer);
    size_t at = 0;
    Json::JsonArray items;
    for (const Video::NextVideo& item : *next) {
        items.push_back(Json::Value(Json::JsonObject{
            { "tag", Json::Value(Json::JsonObject{
                  { "id", Json::Value(item.tagId) }, { "name", Json::Value(item.tagName) } }) },
            { "video", item.video.has_value() ? videosJson[at++] : Json::Value(nullptr) },
        }));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

class VideoLibraryRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/video_library_groups")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&Groups));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_library_videos")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&Videos));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_library_suggestions")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&Suggestions));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_library_continue")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&ContinueWatching));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_library_next")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&Next));
                });
    }
};

}  // namespace

void RegisterVideoLibraryRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static VideoLibraryRouting routing;
}

}  // namespace Endpoints
