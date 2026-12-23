#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <crow.h>

#include "util/json_value.h"

// Reading a request's fields and answering, for the video and live routes.
namespace Endpoints::VideoRoutes {

// {"id": id}
Json::Value IdAnswer(int64_t id);

// The ID at `name`, or 400 and nothing.
std::optional<int64_t> RequiredId(
    const Json::Value& body, const std::string& name, crow::response& resp);

// Each reads an optional field: a missing or null one leaves `out` as it is.
// False, and 400 naming the field, when it is there and is something else.
bool OptionalText(
    const Json::Value& body, const std::string& name, std::string& out, crow::response& resp);
bool OptionalNumber(
    const Json::Value& body, const std::string& name, std::optional<int64_t>& out,
    crow::response& resp);
bool OptionalFlag(
    const Json::Value& body, const std::string& name, bool& out, crow::response& resp);

// 409: a request that is fine in itself and can't be done as things stand.
crow::response Conflict(const std::string& detail);

// The number at `name` in the address, or `defaultValue` without one. Nothing
// when it isn't a whole number of 0 or more.
std::optional<int64_t> QueryNumber(
    const crow::request& req, const char* name, int64_t defaultValue);

}  // namespace Endpoints::VideoRoutes
