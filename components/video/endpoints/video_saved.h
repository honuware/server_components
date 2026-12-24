#pragma once

namespace Endpoints {

// What someone signed in has watched and saved (finding videos, 13.8). It is
// theirs alone: every route here works on the session's own rows, takes no
// person's ID, and has nothing for an admin to read of anyone else's. All
// answer 401 signed out, and close with the watch routes
// (Video::WatchRoutesGate).
//
//   POST /api/video_progress {video_id, position_ms, duration_ms, watched}
//     -> {id, finished, position_ms}. Keeps where the caller is in a video they
//     may watch (404 otherwise). It counts as finished at 90 percent of the
//     video's length; duration_ms, the player's, is used only when the video
//     has none. watched: true is Mark as watched and false undoes it; position_ms
//     may then be left out. Watching again moves the position and leaves it
//     finished.
//   POST /api/video_save {video_id} -> {id}; 404 for a video they may not watch.
//   POST /api/video_unsave {video_id} -> {id}
//   GET /api/video_saved
//     {"items": [...as /api/videos]}: the saved videos the caller may watch,
//     last saved first.
//
//   GET /api/video_saved_views -> {"items": [{id, name, stack, search}]}, by name.
//   POST /api/video_saved_view_save {id, name, stack, search} -> {id}
//     Without an ID it names a new view; with one it renames or replaces the
//     caller's own (404 for anyone else's). stack is as the library routes take
//     it. 400 for a name they already use; 409 past 30 views.
//   POST /api/video_saved_view_delete {id} -> {id}
void RegisterVideoSavedRoutes();

}  // namespace Endpoints
