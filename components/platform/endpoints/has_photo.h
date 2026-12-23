#pragma once

#include <crow.h>
#include "util/json_value.h"

class EndpointAuthHelper;

namespace Endpoints {

// GET /api/has_photo/<string>/<int>
// Returns whether the specified table item has an associated photo.
// Requires authentication. For a row of `people` the caller must also be able to
// read the photo: their own, a table they may read (photo_access.h), or a row the
// app lists as public. Anybody else's is refused the same way with and without one.
Json::Value GetHasPhoto(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    std::string_view tableName,
    int64_t tableItemId);

}  // namespace Endpoints
