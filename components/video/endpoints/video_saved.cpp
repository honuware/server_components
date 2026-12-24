#include "endpoints/video_saved.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/video/video_library_query.h"
#include "business_logic/video/video_watch_service.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/video_watches.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

// One signed-in request: who is asking, their service, and the body.
struct Asked {
    Video::VideoViewer viewer;
    std::optional<Json::Value> body;
};

// 401 signed out. For a POST also 400 for a body that isn't an object.
std::optional<Asked> Ask(
    EndpointAuthHelper& helper, Transaction& transaction, const crow::request& req,
    crow::response& resp, bool readsBody) {
    Asked asked;
    asked.viewer = CurrentViewer(helper, transaction);
    if (!asked.viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return std::nullopt;
    }
    if (readsBody) {
        asked.body = ReadBody(req, resp);
        if (!asked.body.has_value()) {
            return std::nullopt;
        }
    }
    return asked;
}

Video::VideoWatchService ServiceFor(EndpointAuthHelper& helper, const Asked& asked) {
    return Video::VideoWatchService(helper.GetDatabaseHelper(), ViewerFilter(asked.viewer));
}

Json::Value SaveProgress(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Asked> asked = Ask(helper, transaction, req, resp, true);
    if (!asked.has_value()) {
        return {};
    }
    const Json::Value& body = *asked->body;
    const std::optional<int64_t> videoId = RequiredId(body, "video_id", resp);
    if (!videoId.has_value()) {
        return {};
    }
    std::optional<int64_t> positionMs;
    std::optional<int64_t> durationMs;
    bool watched = false;
    if (!OptionalNumber(body, "position_ms", positionMs, resp)
        || !OptionalNumber(body, "duration_ms", durationMs, resp)
        || !OptionalFlag(body, "watched", watched, resp)) {
        return {};
    }
    const Json::Value* watchedField = nullptr;
    const bool marks = body.HasChild("watched", &watchedField) && !watchedField->IsNull();
    if (!marks && !positionMs.has_value()) {
        resp = ErrorResponse::ValidationError("position_ms is required", "position_ms");
        return {};
    }
    if (positionMs.value_or(0) < 0 || durationMs.value_or(0) < 0) {
        resp = ErrorResponse::ValidationError(
            "A position and a length can't be negative.",
            positionMs.value_or(0) < 0 ? "position_ms" : "duration_ms");
        return {};
    }
    Video::VideoWatchService service = ServiceFor(helper, *asked);
    bool kept = true;
    if (positionMs.has_value()) {
        kept = service.SaveProgress(transaction, *videoId, *positionMs, durationMs);
    }
    if (kept && marks) {
        kept = service.MarkWatched(transaction, *videoId, watched);
    }
    if (!kept) {
        resp = VideoNotFound();
        return {};
    }
    const KeyValueTable row = TableHelpers::VideoWatches(helper.GetDatabaseHelper())
        .GetWatch(transaction, *asked->viewer.personId, *videoId);
    return Json::Value(Json::JsonObject{
        { "id", Json::Value(*videoId) },
        { "finished", Json::Value(!row.at("finished_at").empty()) },
        { "position_ms", Json::Value(static_cast<int64_t>(std::stoll(row.at("position_ms")))) },
    });
}

Json::Value SaveOrUnsave(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp, bool saves) {
    const std::optional<Asked> asked = Ask(helper, transaction, req, resp, true);
    if (!asked.has_value()) {
        return {};
    }
    const std::optional<int64_t> videoId = RequiredId(*asked->body, "video_id", resp);
    if (!videoId.has_value()) {
        return {};
    }
    Video::VideoWatchService service = ServiceFor(helper, *asked);
    const bool done = saves
        ? service.Save(transaction, *videoId) : service.Unsave(transaction, *videoId);
    if (!done) {
        resp = VideoNotFound();
        return {};
    }
    return IdAnswer(*videoId);
}

Json::Value ListSaved(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Asked> asked = Ask(helper, transaction, req, resp, false);
    if (!asked.has_value()) {
        return {};
    }
    const std::vector<Video::VideoRecord> videos = ServiceFor(helper, *asked)
        .Saved(transaction, Video::VideoWatchService::kMaxListed);
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(
              VideosJson(transaction, helper.GetDatabaseHelper(), videos, asked->viewer)) } });
}

Json::Value ListViews(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Asked> asked = Ask(helper, transaction, req, resp, false);
    if (!asked.has_value()) {
        return {};
    }
    Json::JsonArray items;
    for (const KeyValueTable& row : ServiceFor(helper, *asked).Views(transaction)) {
        // Kept as the JSON this file wrote: {"stack", "search"}.
        Json::Value kept;
        try {
            kept = Json::Value::FromText(row.at("stack"));
        } catch (const std::exception&) {
        }
        const auto text = [&](const char* name) {
            const Json::Value* field = nullptr;
            return kept.HasChildren() && kept.HasChild(name, &field) && field->Is<std::string>()
                ? field->Get<std::string>() : std::string();
        };
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(static_cast<int64_t>(std::stoll(row.at("id")))) },
            { "name", Json::Value(row.at("name")) },
            { "stack", Json::Value(text("stack")) },
            { "search", Json::Value(text("search")) },
        }));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value SaveView(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Asked> asked = Ask(helper, transaction, req, resp, true);
    if (!asked.has_value()) {
        return {};
    }
    std::optional<int64_t> id;
    std::string name;
    std::string stack;
    std::string search;
    if (!OptionalNumber(*asked->body, "id", id, resp)
        || !OptionalText(*asked->body, "name", name, resp)
        || !OptionalText(*asked->body, "stack", stack, resp)
        || !OptionalText(*asked->body, "search", search, resp)) {
        return {};
    }
    // Only a stack the library routes would read is kept. Whether its IDs are
    // still there is asked when the view is opened.
    std::vector<Video::StackLevel> levels;
    const Video::LibraryProblem problem = Video::ParseStack(stack, levels);
    if (!problem.Ok() || levels.size() > Video::VideoLibraryQuery::kMaxLevels
        || search.size() > 4 * Video::VideoLibraryQuery::kMaxTextLength) {
        resp = ErrorResponse::ValidationError(
            problem.Ok() ? "The stack or the search is too long." : problem.message,
            problem.Ok() && levels.size() <= Video::VideoLibraryQuery::kMaxLevels
                ? "search" : "stack");
        return {};
    }
    const std::string kept = Json::Value(Json::JsonObject{
        { "stack", Json::Value(stack) }, { "search", Json::Value(search) } }).ToString();
    Video::VideoWatchService service = ServiceFor(helper, *asked);
    // An ID of 0 is no view's, and must not quietly add one.
    return ChangeAnswer(
        id.has_value() && *id < 1
            ? service.DeleteView(transaction, -1)
            : service.SaveView(transaction, id, name, kept),
        "There is no such saved view.", resp);
}

Json::Value DeleteView(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Asked> asked = Ask(helper, transaction, req, resp, true);
    if (!asked.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequiredId(*asked->body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    return ChangeAnswer(
        ServiceFor(helper, *asked).DeleteView(transaction, *id),
        "There is no such saved view.", resp);
}

Json::Value Save(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    return SaveOrUnsave(helper, transaction, req, resp, true);
}

Json::Value Unsave(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    return SaveOrUnsave(helper, transaction, req, resp, false);
}

class VideoSavedRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/video_progress")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&SaveProgress));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&Save));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_unsave")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&Unsave));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_saved")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&ListSaved));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_saved_views")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&ListViews));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_saved_view_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&SaveView));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_saved_view_delete")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&DeleteView));
                });
    }
};

}  // namespace

void RegisterVideoSavedRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static VideoSavedRouting routing;
}

}  // namespace Endpoints
