#include "endpoints/video_templates.h"

#include <optional>
#include <string>
#include <utility>

#include "business_logic/video/video_template_service.h"
#include "endpoints/request_fields.h"
#include "endpoints/video_endpoint_helper.h"
#include "endpoints/web_app.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace VideoRoutes;

constexpr const char* kNoSuchTemplate = "There is no such template.";

Json::Value ListTemplates(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request&, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    Json::JsonArray items;
    for (const Video::VideoTemplate& item :
         Video::VideoTemplateService(helper.GetDatabaseHelper()).List(transaction)) {
        items.push_back(Json::Value(Json::JsonObject{
            { "id", Json::Value(item.id) },
            { "name", Json::Value(item.name) },
            { "kind", Json::Value(item.kind) },
            { "design", item.design },
            { "is_default", Json::Value(item.isDefault) },
            { "assets", Json::Value(item.assets) },
            { "created_at", Json::Value(item.createdAtUs) },
            { "updated_at", Json::Value(item.updatedAtUs) },
        }));
    }
    return Json::Value(Json::JsonObject{ { "items", Json::Value(std::move(items)) } });
}

Json::Value SaveTemplate(
    EndpointAuthHelper& helper, Transaction& transaction,
    const crow::request& req, crow::response& resp) {
    if (!RequireManager(helper, transaction, resp)) {
        return {};
    }
    const std::optional<Json::Value> body = ReadBody(req, resp);
    if (!body.has_value()) {
        return {};
    }
    Video::VideoTemplate input;
    std::optional<int64_t> id;
    if (!OptionalNumber(*body, "id", id, resp) || !OptionalText(*body, "name", input.name, resp)
        || !OptionalText(*body, "kind", input.kind, resp)
        || !OptionalFlag(*body, "is_default", input.isDefault, resp)) {
        return {};
    }
    // An ID of 0 is no template's, and must not quietly add one.
    input.id = id.has_value() && *id == 0 ? -1 : id.value_or(0);
    const Json::Value* field = nullptr;
    if (body->HasChild("design", &field)) {
        input.design = *field;
    }
    if (body->HasChild("assets", &field) && !field->IsNull()) {
        bool isNameList = field->IsArray();
        if (isNameList) {
            for (const Json::Value& name : field->GetArray()) {
                if (!name.Is<std::string>()) {
                    isNameList = false;
                    break;
                }
                input.assets.push_back(name.Get<std::string>());
            }
        }
        if (!isNameList) {
            resp = ErrorResponse::ValidationError("assets must be a list of names", "assets");
            return {};
        }
    }
    const Video::SaveTemplateResult result =
        Video::VideoTemplateService(helper.GetDatabaseHelper()).Save(transaction, input);
    switch (result.outcome) {
        case Video::SaveTemplateResult::Outcome::Saved:
            return IdAnswer(result.id);
        case Video::SaveTemplateResult::Outcome::NotFound:
            resp = ErrorResponse::NotFound(kNoSuchTemplate);
            break;
        case Video::SaveTemplateResult::Outcome::Invalid:
            resp = ErrorResponse::ValidationError(result.message, result.field);
            break;
    }
    return {};
}

Json::Value DeleteTemplate(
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
    if (!Video::VideoTemplateService(helper.GetDatabaseHelper()).Delete(transaction, *id)) {
        resp = ErrorResponse::NotFound(kNoSuchTemplate);
        return {};
    }
    return IdAnswer(*id);
}

class VideoTemplateRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/video_templates")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &ListTemplates);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_template_save")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &SaveTemplate);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/video_template_delete")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, SessionUse::Reads, &DeleteTemplate);
                });
    }
};

}  // namespace

void RegisterVideoTemplateRoutes() {
    // Made on the first call; see RegisterWatchVideosRoutes.
    static VideoTemplateRouting routing;
}

}  // namespace Endpoints
