#include "endpoints/request_fields.h"

#include "util/error_response.h"

namespace Endpoints::VideoRoutes {

namespace {

// The field, or nothing when it's missing or null.
const Json::Value* Find(const Json::Value& body, const std::string& name) {
    const Json::Value* field = nullptr;
    return body.HasChild(name, &field) && !field->IsNull() ? field : nullptr;
}

}  // namespace

Json::Value IdAnswer(int64_t id) {
    return Json::Value(Json::JsonObject{ { "id", Json::Value(id) } });
}

std::optional<int64_t> RequiredId(
    const Json::Value& body, const std::string& name, crow::response& resp) {
    const Json::Value* field = Find(body, name);
    if (field == nullptr || !field->Is<int64_t>() || field->Get<int64_t>() < 1) {
        resp = ErrorResponse::ValidationError(name + " is required", name);
        return std::nullopt;
    }
    return field->Get<int64_t>();
}

bool OptionalText(
    const Json::Value& body, const std::string& name, std::string& out, crow::response& resp) {
    const Json::Value* field = Find(body, name);
    if (field == nullptr) {
        return true;
    }
    if (!field->Is<std::string>()) {
        resp = ErrorResponse::ValidationError(name + " must be text", name);
        return false;
    }
    out = field->Get<std::string>();
    return true;
}

bool OptionalNumber(
    const Json::Value& body, const std::string& name, std::optional<int64_t>& out,
    crow::response& resp) {
    const Json::Value* field = Find(body, name);
    if (field == nullptr) {
        return true;
    }
    if (!field->Is<int64_t>()) {
        resp = ErrorResponse::ValidationError(name + " must be a whole number or null", name);
        return false;
    }
    out = field->Get<int64_t>();
    return true;
}

bool OptionalFlag(
    const Json::Value& body, const std::string& name, bool& out, crow::response& resp) {
    const Json::Value* field = Find(body, name);
    if (field == nullptr) {
        return true;
    }
    if (!field->Is<bool>()) {
        resp = ErrorResponse::ValidationError(name + " must be true or false", name);
        return false;
    }
    out = field->Get<bool>();
    return true;
}

crow::response Conflict(const std::string& detail) {
    return ErrorResponse::Create("conflict", "Conflict", 409, detail);
}

std::optional<int64_t> QueryNumber(
    const crow::request& req, const char* name, int64_t defaultValue) {
    const char* given = req.url_params.get(name);
    if (given == nullptr) {
        return defaultValue;
    }
    const std::string text = given;
    // 18 digits always fit.
    if (text.empty() || text.size() > 18
        || text.find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    return std::stoll(text);
}

}  // namespace Endpoints::VideoRoutes
