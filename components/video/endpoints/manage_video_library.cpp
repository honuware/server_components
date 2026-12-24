#include "endpoints/manage_video_library.h"

#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "business_logic/video/video_instructor_source.h"
#include "business_logic/video/video_library_service.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/video_categories.h"
#include "sql_util/table_helpers/video_instructors.h"
#include "sql_util/table_helpers/video_tags.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

constexpr const char* kNoCategory = "There is no such category.";
constexpr const char* kNoTag = "There is no such tag.";

int64_t Number(const KeyValueTable& row, const char* column) {
    return std::stoll(row.at(column));
}

Json::Value ItemsJson(Json::JsonArray items) {
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

// The manager's request body, or an error and nothing.
std::optional<Json::Value> ManagerBody(
    EndpointAuthHelper& helper, Transaction& transaction, const crow::request& req,
    crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return std::nullopt;
    }
    return ReadBody(req, resp);
}

Json::Value ListCategories(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManagerOrInstructor(helper, transaction, resp)) {
        return {};
    }
    // Whoever manages videos counts them all. An instructor's counts are of the
    // videos they may watch or teach, like every other count they're given.
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const TableHelpers::VideoCategories categories(helper.GetDatabaseHelper());
    Json::JsonArray items;
    for (const KeyValueTable& row : viewer.ManagesVideos()
             ? categories.ListAll(transaction)
             : categories.ListForInstructor(transaction, ViewerFilter(viewer), *viewer.personId)) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(Number(row, "id")) },
            { "name", Json::Value(row.at("name")) },
            { "sort_order", Json::Value(Number(row, "sort_order")) },
            { "video_count", Json::Value(Number(row, "video_count")) },
        }));
    }
    return ItemsJson(std::move(items));
}

Json::Value SaveCategory(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ManagerBody(helper, transaction, req, resp);
    if (!body.has_value()) {
        return {};
    }
    std::optional<int64_t> id;
    std::string name;
    if (!OptionalNumber(*body, "id", id, resp) || !OptionalText(*body, "name", name, resp)) {
        return {};
    }
    // An ID of 0 is no category's, and must not quietly add one.
    if (id.has_value() && *id < 1) {
        resp = ErrorResponse::NotFound(kNoCategory);
        return {};
    }
    return ChangeAnswer(
        Video::VideoLibraryService(helper.GetDatabaseHelper()).SaveCategory(transaction, id, name),
        kNoCategory, resp);
}

Json::Value ReorderCategories(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ManagerBody(helper, transaction, req, resp);
    if (!body.has_value()) {
        return {};
    }
    std::optional<std::vector<int64_t>> ids;
    if (!OptionalIdList(*body, "ids", ids, resp)) {
        return {};
    }
    // Asked for rather than assumed, as every whole list is.
    if (!ids.has_value()) {
        resp = ErrorResponse::ValidationError("ids must be a list of IDs", "ids");
        return {};
    }
    const Video::LibraryChange change =
        Video::VideoLibraryService(helper.GetDatabaseHelper()).ReorderCategories(transaction, *ids);
    if (change.outcome != Video::LibraryChange::Outcome::Done) {
        return ChangeAnswer(change, kNoCategory, resp);
    }
    return Json::Value(Json::JsonObject{});
}

Json::Value DeleteCategory(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ManagerBody(helper, transaction, req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequiredId(*body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    return ChangeAnswer(
        Video::VideoLibraryService(helper.GetDatabaseHelper()).DeleteCategory(transaction, *id),
        kNoCategory, resp);
}

Json::Value ListTags(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManagerOrInstructor(helper, transaction, resp)) {
        return {};
    }
    // An instructor is offered the tags of videos they may watch or teach, and
    // no other: a tag found only on a video they can't see would tell of it.
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const TableHelpers::VideoTags tags(helper.GetDatabaseHelper());
    Json::JsonArray items;
    for (const KeyValueTable& row : viewer.ManagesVideos()
             ? tags.ListAll(transaction)
             : tags.ListForInstructor(transaction, ViewerFilter(viewer), *viewer.personId)) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(Number(row, "id")) },
            { "name", Json::Value(row.at("name")) },
            { "video_count", Json::Value(Number(row, "video_count")) },
            { "ordered", Json::Value(row.at("ordered") == "t") },
        }));
    }
    return ItemsJson(std::move(items));
}

Json::Value RenameTag(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ManagerBody(helper, transaction, req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequiredId(*body, "id", resp);
    std::string name;
    if (!id.has_value() || !OptionalText(*body, "name", name, resp)) {
        return {};
    }
    return ChangeAnswer(
        Video::VideoLibraryService(helper.GetDatabaseHelper()).RenameTag(transaction, *id, name),
        kNoTag, resp);
}

Json::Value MergeTags(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ManagerBody(helper, transaction, req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequiredId(*body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    const std::optional<int64_t> intoId = RequiredId(*body, "into_id", resp);
    if (!intoId.has_value()) {
        return {};
    }
    return ChangeAnswer(
        Video::VideoLibraryService(helper.GetDatabaseHelper()).MergeTags(transaction, *id, *intoId),
        kNoTag, resp);
}

Json::Value DeleteTag(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    const std::optional<Json::Value> body = ManagerBody(helper, transaction, req, resp);
    if (!body.has_value()) {
        return {};
    }
    const std::optional<int64_t> id = RequiredId(*body, "id", resp);
    if (!id.has_value()) {
        return {};
    }
    return ChangeAnswer(
        Video::VideoLibraryService(helper.GetDatabaseHelper()).DeleteTag(transaction, *id),
        kNoTag, resp);
}

Json::Value ListInstructorChoices(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    Json::JsonArray items;
    const auto source = helper.GetService<Video::VideoInstructorSource>();
    if (source) {
        const std::vector<int64_t> ids =
            source->GetInstructorPersonIds(transaction, helper.GetDatabaseHelper());
        // The names and nothing else of theirs.
        for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
                 "SELECT id, btrim(first_name || ' ' || last_name) AS name FROM people "
                 "WHERE id = ANY($1::bigint[]) ORDER BY 2, 1",
                 TableHelpers::BigintArrayText(ids))) {
            items.push_back(Json::Value(Json::JsonObject{
                { "person_id", Json::Value(Number(row, "id")) },
                { "name", Json::Value(row.at("name")) },
            }));
        }
    }
    return ItemsJson(std::move(items));
}

// 401, or 403 for someone who neither manages videos nor is an instructor of a
// video with the tag, and false.
bool RequireTagOrderer(
    EndpointAuthHelper& helper, Transaction& transaction, std::optional<int64_t> tagId,
    crow::response& resp) {
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    if (!viewer.personId.has_value()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return false;
    }
    if (viewer.ManagesVideos()
        || (tagId.has_value()
            && TableHelpers::VideoInstructors(helper.GetDatabaseHelper())
                   .TeachesVideoWithTag(transaction, *viewer.personId, *tagId))) {
        return true;
    }
    resp = ErrorResponse::NotAuthorized("Managing videos needs a permission you don't have.");
    return false;
}

// The tag and its videos in order, or nothing when there's no such tag. The
// list is whole, as an order is saved whole. An instructor who doesn't manage
// videos gets a video they may neither watch nor teach as a place in the order
// and nothing more: `hidden`, with no title or status.
std::optional<Json::JsonObject> TagVideosJson(
    EndpointAuthHelper& helper, Transaction& transaction, int64_t tagId) {
    TableHelpers::VideoTags tags(helper.GetDatabaseHelper());
    const KeyValueTable tag = tags.GetTag(transaction, tagId);
    if (tag.empty()) {
        return std::nullopt;
    }
    const Video::VideoViewer viewer = CurrentViewer(helper, transaction);
    const bool all = viewer.ManagesVideos() || !viewer.personId.has_value();
    std::set<int64_t> shown;
    if (!all) {
        for (int64_t id : tags.VideoIdsShownTo(
                 transaction, tagId, ViewerFilter(viewer), *viewer.personId)) {
            shown.insert(id);
        }
    }
    Json::JsonArray items;
    for (const KeyValueTable& row : tags.ListVideosOfTag(transaction, tagId)) {
        const bool hidden = !all && shown.count(Number(row, "video_id")) == 0;
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(Number(row, "video_id")) },
            { "title", hidden ? Json::Value(nullptr) : Json::Value(row.at("title")) },
            { "status", hidden ? Json::Value(nullptr) : Json::Value(row.at("status")) },
            { "hidden", Json::Value(hidden) },
            { "position", row.at("position").empty()
                  ? Json::Value(nullptr) : Json::Value(Number(row, "position")) },
        }));
    }
    return Json::JsonObject{
        { "tag", Json::Value(Json::JsonObject{
              { "id", Json::Value(tagId) }, { "name", Json::Value(tag.at("name")) } }) },
        { "items", Json::Value(std::move(items)) },
    };
}

Json::Value ListTagVideos(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp, int64_t tagId) {
    if (!RequireTagOrderer(helper, transaction, tagId, resp)) {
        return {};
    }
    std::optional<Json::JsonObject> body =
        TagVideosJson(helper, transaction, tagId);
    if (!body.has_value()) {
        resp = ErrorResponse::NotFound(kNoTag);
        return {};
    }
    return Json::Value(std::move(*body));
}

Json::Value SaveTagOrder(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    // The tag is read before the gate, which depends on it; a body without one
    // is refused as anyone's would be.
    std::optional<int64_t> tagId;
    Json::Value body;
    try {
        body = Json::Value::FromText(req.body);
        if (body.HasChildren()) {
            tagId = ReadNumber(body, "tag_id");
        }
    } catch (const std::exception&) {
    }
    if (!RequireTagOrderer(helper, transaction, tagId, resp)) {
        return {};
    }
    if (!body.HasChildren()) {
        resp = ErrorResponse::BadRequest("Send a JSON object.");
        return {};
    }
    if (!RequiredId(body, "tag_id", resp).has_value()) {
        return {};
    }
    std::optional<std::vector<int64_t>> videoIds;
    bool ordered = true;
    if (!OptionalIdList(body, "video_ids", videoIds, resp)
        || !OptionalFlag(body, "ordered", ordered, resp)) {
        return {};
    }
    Video::VideoLibraryService service(helper.GetDatabaseHelper());
    if (!ordered) {
        return ChangeAnswer(service.ClearTagOrder(transaction, *tagId), kNoTag, resp);
    }
    if (!videoIds.has_value()) {
        resp = ErrorResponse::ValidationError("video_ids must be a list of IDs", "video_ids");
        return {};
    }
    const Video::LibraryChange change = service.SaveTagOrder(transaction, *tagId, *videoIds);
    if (change.outcome == Video::LibraryChange::Outcome::Conflict) {
        // With the list as it is now, so nothing is lost without anyone seeing.
        const std::optional<Json::JsonObject> current =
            TagVideosJson(helper, transaction, *tagId);
        resp = ErrorResponse::Create(
            "conflict", "Conflict", 409, change.message,
            current.has_value() ? *current : Json::JsonObject{});
        return {};
    }
    return ChangeAnswer(change, kNoTag, resp);
}

class ManageVideoLibraryRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/video_categories")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListCategories);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_category_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SaveCategory);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_categories_reorder")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ReorderCategories);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_category_delete")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &DeleteCategory);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_tags")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListTags);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_tag_rename")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &RenameTag);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_tag_merge")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &MergeTags);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_tag_delete")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &DeleteTag);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_instructor_choices")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListInstructorChoices);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_tag_videos/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t tagId) {
                    Handle(webApp, req, resp, SessionUse::Reads,
                        [tagId](EndpointAuthHelper& helper, Transaction& transaction,
                            const crow::request&, crow::response& answer) {
                            return ListTagVideos(helper, transaction, answer, tagId);
                        });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_tag_order_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SaveTagOrder);
                });
    }
};

}  // namespace

void RegisterManageVideoLibraryRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static ManageVideoLibraryRouting routing;
}

}  // namespace Endpoints
