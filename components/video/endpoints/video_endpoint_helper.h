#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <crow.h>

#include "business_logic/video/video_access_policy.h"
#include "business_logic/video/video_key_value_table.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/json_value.h"

// What the video routes share.
namespace Endpoints::VideoRoutes {

// Whether a route reads who is signed in. One that doesn't never touches the
// session cookie.
enum class SessionUse { Reads, Ignores };

// Does one request's work inside its transaction: sets `resp` to an error, or
// leaves it at 200 and returns the body.
using Handler = std::function<Json::Value(
    EndpointAuthHelper&, Transaction&, const crow::request&, crow::response&)>;

// Runs the handler and sends its answer. No answer is cached: each depends on
// who asked, and one carries a share link's token. An exception answers 500
// without saying what it was.
void Handle(
    WebApp* webApp, const crow::request& req, crow::response& resp,
    SessionUse sessionUse, const Handler& handler);

// Who is asking, through the app's EffectivePermissionsProvider when it has one.
Video::VideoViewer CurrentViewer(EndpointAuthHelper& helper, Transaction& transaction);

// 401 signed out and 403 without manage_videos (or being an admin), and false.
bool RequireManager(EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp);

// The one answer for a video that isn't there and one the caller may not see,
// so nobody learns which it was.
crow::response VideoNotFound();

// The request's JSON object, or 400 and nothing. The error never quotes the
// body: it can hold a share link's token.
std::optional<Json::Value> ReadBody(const crow::request& req, crow::response& resp);

// A whole number at `name`. Missing, null, text or a fraction gives nothing.
std::optional<int64_t> ReadNumber(const Json::Value& body, std::string_view name);

// Each video's poster (its source photo's ID), for those that have one. The
// poster is the video's photo in the framework's photo tables.
std::map<int64_t, int64_t> PosterPhotoIds(
    Transaction& transaction, const std::vector<int64_t>& videoIds);

// {id, title, description, duration_ms, poster_photo_id, visibility}, with null
// for a length or poster there isn't.
Json::JsonObject VideoJson(
    const Video::VideoRecord& video, const std::map<int64_t, int64_t>& posterPhotoIds);

Json::Value NumberOrNull(const std::optional<int64_t>& number);

}  // namespace Endpoints::VideoRoutes
