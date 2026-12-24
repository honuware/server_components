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
#include "business_logic/video/video_details.h"
#include "business_logic/video/video_library_service.h"
#include "business_logic/video/video_library_settings.h"
#include "business_logic/video/video_key_value_table.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/videos.h"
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

// As RequireManager, and also true for someone who is an instructor of any video:
// for the lists an instructor's form chooses from.
bool RequireManagerOrInstructor(
    EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp);

// As RequireManager, and also true for an instructor of the video whose ID the
// request's body has at `idField`. Anything else is the 403 of someone without
// the permission, whether or not there is such a video.
bool RequireManagerOrInstructorOf(
    EndpointAuthHelper& helper, Transaction& transaction, const crow::request& req,
    const char* idField, crow::response& resp);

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

// The handler, asked only while the app has the watch routes open
// (Video::WatchRoutesGate). Closed, the request isn't looked at and answers the
// 404 of a video that isn't there.
Handler WhenVideosOpen(Handler handler);

// The viewer as the lists' rule takes one (TableHelpers::VideoViewerCondition).
TableHelpers::VideosFilter ViewerFilter(const Video::VideoViewer& viewer);

// The site's time zone and how long a video is new, from the app's
// VideoLibrarySettingsSource when it has one.
Video::VideoLibrarySettings LibrarySettings(EndpointAuthHelper& helper, Transaction& transaction);

// VideoJson and how the video is filed: instructors [{person_id, name}] (names
// only, never anything else about a person), category {id, name} or null, tags
// [{id, name}] and added_at (microseconds, or null). For someone signed in also
// saved, finished and position_ms, which are their own.
Json::JsonArray VideosJson(
    Transaction& transaction, DatabaseHelper databaseHelper,
    const std::vector<Video::VideoRecord>& videos, const Video::VideoViewer& viewer);

// Adds the filing fields above to one video's JSON.
void AddDetailsJson(
    Json::JsonObject& item, const Video::VideoRecord& video,
    const Video::VideoDetails& details, bool signedIn);

// The answer to a change of the library: {id}, or 404 with `notFound`, 400
// naming the field, or 409.
Json::Value ChangeAnswer(
    const Video::LibraryChange& change, const std::string& notFound, crow::response& resp);

// A list of IDs at `name`. Nothing when it is missing or null; false, and 400
// naming the field, when it is anything else.
bool OptionalIdList(
    const Json::Value& body, const std::string& name,
    std::optional<std::vector<int64_t>>& out, crow::response& resp);

}  // namespace Endpoints::VideoRoutes
