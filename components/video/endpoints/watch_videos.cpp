#include "endpoints/watch_videos.h"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/auth/proxy_trust.h"
#include "business_logic/video/playback_resolver.h"
#include "business_logic/video/share_link_gate.h"
#include "business_logic/video/share_link_service.h"
#include "business_logic/video/video_access_policy.h"
#include "business_logic/video/video_service.h"
#include "business_logic/video/watch_routes_gate.h"
#include "endpoints/chapters.h"
#include "endpoints/csrf_guard.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/videos.h"
#include "util/error_response.h"
#include "util/thread_pool.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

constexpr const char* kShareRoute = "/api/video_by_share";
constexpr int64_t kDefaultPageSize = 20;
constexpr int64_t kMaxPageSize = 100;
// A page past this holds nothing on any real site, and stays clear of overflow.
constexpr int64_t kMaxPage = 1000000;

// The number in the address, or the default when it isn't there. Nothing when it
// isn't a number from 1 to `maximum`.
std::optional<int64_t> PageNumber(
    const crow::request& req, const char* name, int64_t defaultValue, int64_t maximum) {
    const char* given = req.url_params.get(name);
    if (given == nullptr) {
        return defaultValue;
    }
    const std::string text = given;
    if (text.empty() || text.size() > 9
        || text.find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    const int64_t number = std::stoll(text);
    return number >= 1 && number <= maximum ? std::optional<int64_t>(number) : std::nullopt;
}

Json::Value TextOrNull(const std::string& text) {
    return text.empty() ? Json::Value(nullptr) : Json::Value(text);
}

// The whole body for one video, which its page and a share link both get.
Json::Value WatchJson(
    EndpointAuthHelper& helper, Transaction& transaction, const Video::VideoRecord& video) {
    const Video::PlaybackDescriptor playback =
        Video::PlaybackResolver(helper.GetDatabaseHelper()).ResolveVideo(transaction, video.id);
    Json::JsonObject body = VideoJson(video, PosterPhotoIds(transaction, { video.id }));
    body["playback"] = Json::Value(Json::JsonObject{
        { "kind", Json::Value(playback.kind) },
        { "youtube_id", TextOrNull(playback.youtubeId) },
        { "url", TextOrNull(playback.url) },
        { "mime_type", TextOrNull(playback.mimeType) },
    });
    body["chapters"] = ChaptersJson(transaction, helper.GetDatabaseHelper(), video.id);
    return Json::Value(std::move(body));
}

Json::Value ListVideos(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<int64_t> page = PageNumber(req, "page", 1, kMaxPage);
    const std::optional<int64_t> pageSize =
        PageNumber(req, "page_size", kDefaultPageSize, kMaxPageSize);
    if (!page.has_value() || !pageSize.has_value()) {
        resp = ErrorResponse::ValidationError(
            "page starts at 1, and page_size is 1 to 100.", page.has_value() ? "page_size" : "page");
        return {};
    }
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    int64_t total = 0;
    const KeyValueTableArray rows = TableHelpers::Videos(helper.GetDatabaseHelper()).ListPage(
        transaction,
        TableHelpers::VideosFilter::ForViewer(
            viewer.personId, viewer.ManagesVideos(),
            { viewer.permissionIds.begin(), viewer.permissionIds.end() }),
        *page, *pageSize, &total);

    std::vector<Video::VideoRecord> videos;
    std::vector<int64_t> ids;
    for (const KeyValueTable& row : rows) {
        videos.push_back(Video::VideoFromKeyValueTable(row));
        ids.push_back(videos.back().id);
    }
    const std::map<int64_t, int64_t> posters = PosterPhotoIds(transaction, ids);
    Json::JsonArray items;
    for (const Video::VideoRecord& video : videos) {
        items.push_back(Json::Value(VideoJson(video, posters)));
    }
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(std::move(items)) },
        { "total", Json::Value(total) },
    });
}

Json::Value GetVideo(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp, int64_t videoId) {
    const std::optional<Video::VideoRecord> video =
        Video::VideoService(helper.GetDatabaseHelper()).Load(transaction, videoId);
    if (!video.has_value()
        || !Video::VideoAccessPolicy::CanView(CurrentViewer(helper, transaction), *video)) {
        resp = VideoNotFound();
        return {};
    }
    return WatchJson(helper, transaction, *video);
}

Json::Value GetVideoByShare(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const Json::Value* token = nullptr;
    if (!body->HasChild("token", &token) || !token->Is<std::string>()
        || token->Get<std::string>().empty()) {
        resp = ErrorResponse::ValidationError("token is required", "token");
        return {};
    }
    const std::string ip = Auth::ResolveClientIp(req);
    const DatabaseHelper databaseHelper = helper.GetDatabaseHelper();
    if (!Video::ShareLinkGate(databaseHelper).Allows(transaction, helper.GetSecretsHelper(), ip)) {
        resp = ErrorResponse::TooManyAttempts();
        return {};
    }
    const std::optional<Video::VideoRecord> video =
        Video::ShareLinkService(databaseHelper).FindVideo(transaction, token->Get<std::string>());
    if (video.has_value()) {
        return WatchJson(helper, transaction, *video);
    }
    resp = VideoNotFound();
    // Recorded after the answer, and last: nothing here may use the database
    // once a queued task might.
    ThreadPool::GetInstance().Queue(
        [provider = helper.GetTransactionProvider(), databaseHelper, ip]() {
            try {
                provider->RunInTransaction([&](Transaction& queued) {
                    Video::ShareLinkGate(databaseHelper).RecordFailure(queued, ip);
                });
            } catch (...) {
                // One attempt not counted; the worker goes on.
            }
        });
    return {};
}

// The handler, asked only while the app has the watch routes open. Closed, the
// request isn't looked at: nothing it holds changes the answer.
Handler WhenOpen(Handler handler) {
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

class WatchVideosRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/videos")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenOpen(&ListVideos));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t videoId) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        WhenOpen([videoId](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request&, crow::response& answer) {
                            return GetVideo(helper, transaction, answer, videoId);
                        }));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_by_share")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Ignores, WhenOpen(&GetVideoByShare));
                });
        // Someone opening a link may be signed out, with no CSRF cookie. Nothing
        // is lost: the route acts on nobody's session.
        webApp->GetApp().get_middleware<CsrfGuard>().AllowWithoutToken(kShareRoute);
    }
};

}  // namespace

void RegisterWatchVideosRoutes() {
    // Made on the first call, not when the library loads: that is what keeps
    // the routes out of an app that never asks for them.
    static WatchVideosRouting routing;
}

}  // namespace Endpoints
