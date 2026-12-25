#include "endpoints/video_transcripts.h"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/video/transcript_search.h"
#include "business_logic/video/transcript_service.h"
#include "business_logic/video/video_access_policy.h"
#include "business_logic/video/video_service.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

// The number at `name` in a line, or 400 and nothing.
std::optional<int64_t> LineTime(
    const Json::Value& line, const char* name, crow::response& resp) {
    std::optional<int64_t> time;
    if (!OptionalNumber(line, name, time, resp)) {
        return std::nullopt;
    }
    if (!time.has_value()) {
        resp = ErrorResponse::ValidationError(std::string("Every line needs a ") + name, name);
    }
    return time;
}

Json::JsonObject LineJson(const TableHelpers::VideoTranscriptLine& line) {
    return {
        { "start_ms", Json::Value(line.startMs) },
        { "end_ms", Json::Value(line.endMs) },
        { "text", Json::Value(line.words) },
    };
}

Json::Value SaveTranscript(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManagerOrInstructorOf(helper, transaction, req, "video_id", resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> videoId = RequiredId(*body, "video_id", resp);
    if (!videoId.has_value()) {
        return {};
    }
    Video::Transcript transcript;
    if (!OptionalText(*body, "language", transcript.language, resp)) {
        return {};
    }
    const Json::Value* list = nullptr;
    // Asked for rather than assumed: leaving it out must not delete them all.
    if (!body->HasChild("lines", &list) || !list->IsArray()) {
        resp = ErrorResponse::ValidationError("lines must be a list", "lines");
        return {};
    }
    for (const Json::Value& item : list->GetArray()) {
        TableHelpers::VideoTranscriptLine line;
        const std::optional<int64_t> start = LineTime(item, "start_ms", resp);
        if (!start.has_value()) {
            return {};
        }
        const std::optional<int64_t> end = LineTime(item, "end_ms", resp);
        if (!end.has_value() || !OptionalText(item, "text", line.words, resp)) {
            return {};
        }
        line.startMs = *start;
        line.endMs = *end;
        transcript.lines.push_back(std::move(line));
    }
    return ChangeAnswer(
        Video::TranscriptService(helper.GetDatabaseHelper())
            .Replace(transaction, *videoId, transcript),
        "There is no such video.", resp);
}

Json::Value GetTranscript(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    // 0 is no video's ID.
    const int64_t videoId = QueryNumber(req, "video_id", 0).value_or(0);
    if (videoId < 1) {
        resp = ErrorResponse::ValidationError("video_id is required", "video_id");
        return {};
    }
    const std::optional<Video::VideoRecord> video =
        Video::VideoService(helper.GetDatabaseHelper()).Load(transaction, videoId);
    if (!video.has_value()
        || !Video::VideoAccessPolicy::CanView(CurrentViewer(helper, transaction), *video)) {
        resp = VideoNotFound();
        return {};
    }
    const Video::Transcript transcript =
        Video::TranscriptService(helper.GetDatabaseHelper()).Load(transaction, videoId);
    Json::JsonArray lines;
    for (const TableHelpers::VideoTranscriptLine& line : transcript.lines) {
        lines.push_back(Json::Value(LineJson(line)));
    }
    return Json::Value(Json::JsonObject{
        { "video_id", Json::Value(videoId) },
        { "language", transcript.lines.empty()
              ? Json::Value(nullptr) : Json::Value(transcript.language) },
        { "lines", Json::Value(std::move(lines)) },
    });
}

Json::Value SearchTranscripts(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const char* given = req.url_params.get("q");
    const Video::TranscriptMatches found =
        Video::TranscriptSearch(helper.GetDatabaseHelper(), LibrarySettings(helper, transaction))
            .Find(transaction, ViewerFilter(viewer), given == nullptr ? "" : given);
    if (!found.problem.Ok()) {
        resp = ErrorResponse::ValidationError(found.problem.message, found.problem.field);
        return {};
    }
    // A video with several lines is looked up once.
    std::map<int64_t, Json::Value> videos;
    std::vector<Video::VideoRecord> records;
    for (const Video::TranscriptMatch& match : found.matches) {
        if (videos.emplace(match.video.id, Json::Value()).second) {
            records.push_back(match.video);
        }
    }
    Json::JsonArray described =
        VideosJson(transaction, helper.GetDatabaseHelper(), records, viewer);
    for (size_t i = 0; i < records.size(); ++i) {
        videos[records[i].id] = std::move(described[i]);
    }
    Json::JsonArray items;
    for (const Video::TranscriptMatch& match : found.matches) {
        Json::JsonObject item = LineJson(match.line);
        item["language"] = Json::Value(match.language);
        item["video"] = videos[match.video.id];
        items.push_back(Json::Value(std::move(item)));
    }
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(std::move(items)) },
        { "total", Json::Value(found.total) },
    });
}

Json::Value ListSearchTotals(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const Video::SearchTotals totals =
        Video::TranscriptSearch(helper.GetDatabaseHelper(), LibrarySettings(helper, transaction))
            .FoundNothing(transaction);
    Json::JsonArray items;
    for (const Video::SearchTotal& item : totals.items) {
        items.push_back(Json::Value(Json::JsonObject{
            { "words", Json::Value(item.words) },
            { "count", Json::Value(item.count) },
            { "last_day", Json::Value(item.lastDay) },
        }));
    }
    return Json::Value(Json::JsonObject{
        { "items", Json::Value(std::move(items)) },
        { "total", Json::Value(totals.total) },
        { "kept_days", Json::Value(totals.keptDays) },
    });
}

class VideoTranscriptRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/video_transcript_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SaveTranscript);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_transcript")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, WhenVideosOpen(&GetTranscript));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_transcript_search")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        WhenVideosOpen(&SearchTranscripts));
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_search_totals")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListSearchTotals);
                });
    }
};

}  // namespace

void RegisterVideoTranscriptRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static VideoTranscriptRouting routing;
}

}  // namespace Endpoints
