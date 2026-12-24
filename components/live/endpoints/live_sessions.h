#pragma once

#include <crow.h>

#include "endpoints/video_endpoint_helper.h"

// Live sessions: what a visitor sees, and scheduling and running them. Times are
// microseconds since epoch.
//
// For anyone:
//   GET /api/live_sessions
//     {"items": [{id, title, description, scheduled_start_at, status, visibility,
//     started_at, ended_at}]}: the upcoming and live ones the caller may watch, live
//     ones first and then the soonest. Never says where one is broadcast.
//   GET /api/live_session/{id}
//     The same fields, "recording_video_id" and "playback": {kind, youtube_id, url,
//     mime_type}, as GET /api/video/{id} has. Playback is the broadcast while the
//     session is live, the recording once there is one, and kind "none" otherwise.
//     The recording is a video with its own rule for who may watch: a caller who may
//     not gets no recording_video_id and kind "none". 404 for a session the caller
//     may not watch, the same as for one that doesn't exist.
//
// For managers (401 signed out, 403 without manage_videos or being an admin):
//   GET /api/manage_live_sessions
//     {"items": [...]}, every session, latest start first: the fields above without
//     playback, and source_url (an address to paste, or ""), permission_ids, video_id,
//     created_at and updated_at.
//   POST /api/live_session_create {title, description, scheduled_start_at, source_url,
//     visibility, permission_ids} -> {id}. source_url is the broadcast's YouTube
//     address and may be added later.
//   POST /api/live_session_update, the same fields and id -> {id}. It replaces them
//     all, and never the status or the recording.
//   POST /api/live_session_start {id}, /api/live_session_end {id} and
//   /api/live_session_cancel {id} -> {id}. The status only moves forward: 409 for a
//     move it can't make. Asking again for the one it has is harmless.
//   POST /api/live_session_attach_recording {id, video_id} -> {id}. Once the session
//     has ended (409 before); null takes the recording off.
//
// While the app's Live::WatchRoutesGate says they are closed, the two routes for
// anyone answer 404 to everyone, managers too: the answer for a session that doesn't
// exist. The managers' routes go on.
namespace Endpoints {

namespace LiveRoutes {

// The one answer for a session that isn't there and one the caller may not watch.
crow::response SessionNotFound();

// The handler, asked only while the app's Live::WatchRoutesGate says open (or there is
// none). Closed, the answer is SessionNotFound() and the request isn't looked at:
// nothing it holds, nor who sent it, changes the answer.
VideoRoutes::Handler WhenOpen(VideoRoutes::Handler handler);

}  // namespace LiveRoutes

void RegisterLiveSessionRoutes();

}  // namespace Endpoints
