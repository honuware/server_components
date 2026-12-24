#pragma once

namespace Endpoints {

// The routes a page that shows videos calls. None needs a session: each answers
// with what the caller may watch.
//
//   GET /api/videos?page=1&page_size=20
//     {"items": [{id, title, description, duration_ms, poster_photo_id,
//     visibility}], "total": n}, newest first. `ready` videos the caller may
//     watch, and never a `link` one: whoever has the link has the video. The
//     page starts at 1 and page_size is 1 to 100 (400 otherwise).
//
//   GET /api/video/{id}
//     The same fields and "playback": {kind, youtube_id, url, mime_type}, where
//     kind is "youtube", "file" or "none" (nothing this server can play) and
//     what a kind doesn't use is null; and "chapters": [{start_ms, title,
//     kind_id, kind, icon}], first to last, where the last three are null for a
//     chapter of no kind. 404 for a video the caller may not see,
//     the same as for one that doesn't exist.
//
//   POST /api/video_by_share {"token": "..."}
//     The body of /api/video/{id}, for anyone with a working share link. A POST
//     so the token stays out of server logs and browser histories. An unknown
//     token and a link that no longer works both answer that same 404. Too many
//     of those from one address answer 429 (Video::ShareLinkGate). It never
//     reads the session, so it needs no CSRF token.
//
// While the app's Video::WatchRoutesGate says they are closed, all three answer
// 404 to everyone, whatever was sent, and a share token is neither looked up nor
// counted. The answer for one video or a link is the one for a video that
// doesn't exist.
void RegisterWatchVideosRoutes();

}  // namespace Endpoints
