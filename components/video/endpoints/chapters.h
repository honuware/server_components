#pragma once

#include "util/json_value.h"

#include <cstdint>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

// The routes that change a video's chapters and the kinds a chapter can be.
// Every one answers 401 signed out and 403 to anyone who is neither an admin nor
// a holder of manage_videos. Everyone else reads a video's chapters with the
// video, in GET /api/video/{id} (watch_videos.h).
//
// An instructor of a video may save its chapters too, and anyone who is an
// instructor of some video may read the kinds to choose from.
//
//   POST /api/video_chapters_save {video_id, chapters: [{start_ms, title,
//     kind_id}]} -> {id}, the video's. Puts these in place of all the video has;
//     [] leaves none. kind_id may be null. 400 naming the field when the starts
//     don't go up or are outside the video; 404 for no such video.
//
//   GET /api/video_chapter_kinds
//     {"items": [{id, name, icon, sort_order}]}, in sort_order.
//   POST /api/video_chapter_kind_save {id, name, icon, sort_order} -> {id}. No id
//     adds one. 404 for an unknown id.
//   POST /api/video_chapter_kind_delete {id} -> {id}. 409 while a chapter has it.
namespace Endpoints {

namespace VideoRoutes {

// A video's chapters: [{start_ms, title, kind_id, kind, icon}], with null for the
// last three when a chapter has no kind. Only for a caller who may watch it.
Json::Value ChaptersJson(Transaction& transaction, DatabaseHelper databaseHelper, int64_t videoId);

}  // namespace VideoRoutes

void RegisterChapterRoutes();

}  // namespace Endpoints
