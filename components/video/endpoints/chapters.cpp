#include "endpoints/chapters.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/video/chapter_service.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

Json::Value Answer(
    const Video::ChapterResult& result, const std::string& notFound, crow::response& resp) {
    switch (result.outcome) {
        case Video::ChapterResult::Outcome::Saved:
            return IdAnswer(result.id);
        case Video::ChapterResult::Outcome::NotFound:
            resp = ErrorResponse::NotFound(notFound);
            break;
        case Video::ChapterResult::Outcome::InUse:
            resp = Conflict("Some chapters are of this kind. Change them first.");
            break;
        case Video::ChapterResult::Outcome::Invalid:
            resp = ErrorResponse::ValidationError(result.message, result.field);
            break;
    }
    return {};
}

Json::Value SaveChapters(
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
    const Json::Value* list = nullptr;
    // Asked for rather than assumed: leaving it out must not delete them all.
    if (!body->HasChild("chapters", &list) || !list->IsArray()) {
        resp = ErrorResponse::ValidationError("chapters must be a list", "chapters");
        return {};
    }
    std::vector<Video::Chapter> chapters;
    for (const Json::Value& item : list->GetArray()) {
        Video::Chapter chapter;
        std::optional<int64_t> start;
        if (!OptionalNumber(item, "start_ms", start, resp)
            || !OptionalText(item, "title", chapter.title, resp)
            || !OptionalNumber(item, "kind_id", chapter.kindId, resp)) {
            return {};
        }
        if (!start.has_value()) {
            resp = ErrorResponse::ValidationError("Every chapter needs a start_ms", "start_ms");
            return {};
        }
        chapter.startMs = *start;
        chapters.push_back(std::move(chapter));
    }
    return Answer(
        Video::ChapterService(helper.GetDatabaseHelper()).Replace(transaction, *videoId, chapters),
        "There is no such video.", resp);
}

Json::Value ListKinds(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManagerOrInstructor(helper, transaction, resp)) {
        return {};
    }
    Json::JsonArray items;
    for (const Video::ChapterKind& kind :
         Video::ChapterService(helper.GetDatabaseHelper()).ListKinds(transaction)) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(kind.id) },
            { "name", Json::Value(kind.name) },
            { "icon", Json::Value(kind.icon) },
            { "sort_order", Json::Value(kind.sortOrder) },
        }));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value SaveKind(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    Video::ChapterKind kind;
    std::optional<int64_t> id;
    std::optional<int64_t> sortOrder;
    if (!OptionalNumber(*body, "id", id, resp) || !OptionalText(*body, "name", kind.name, resp)
        || !OptionalText(*body, "icon", kind.icon, resp)
        || !OptionalNumber(*body, "sort_order", sortOrder, resp)) {
        return {};
    }
    // An ID of 0 is no kind's, and must not quietly add one.
    kind.id = id.has_value() && *id == 0 ? -1 : id.value_or(0);
    kind.sortOrder = sortOrder.value_or(0);
    return Answer(
        Video::ChapterService(helper.GetDatabaseHelper()).SaveKind(transaction, kind),
        "There is no such chapter kind.", resp);
}

Json::Value DeleteKind(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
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
    return Answer(
        Video::ChapterService(helper.GetDatabaseHelper()).DeleteKind(transaction, *id),
        "There is no such chapter kind.", resp);
}

class ChapterRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/video_chapters_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SaveChapters);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_chapter_kinds")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListKinds);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_chapter_kind_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SaveKind);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_chapter_kind_delete")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &DeleteKind);
                });
    }
};

}  // namespace

Json::Value VideoRoutes::ChaptersJson(
    Transaction& transaction, DatabaseHelper databaseHelper, int64_t videoId) {
    Json::JsonArray chapters;
    for (const Video::Chapter& chapter :
         Video::ChapterService(databaseHelper).List(transaction, videoId)) {
        const bool hasKind = chapter.kindId.has_value();
        chapters.push_back(Json::Value(Json::JsonObject{
            { "start_ms", Json::Value(chapter.startMs) },
            { "title", Json::Value(chapter.title) },
            { "kind_id", NumberOrNull(chapter.kindId) },
            { "kind", hasKind ? Json::Value(chapter.kindName) : Json::Value(nullptr) },
            { "icon", hasKind ? Json::Value(chapter.kindIcon) : Json::Value(nullptr) },
        }));
    }
    return Json::Value(std::move(chapters));
}

void RegisterChapterRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static ChapterRouting routing;
}

}  // namespace Endpoints
