#pragma once

// Joining a live session on camera. Live::ParticipationService has the moves.
//
// For a viewer, signed in (401 otherwise) and allowed to watch (404 otherwise, as
// GET /api/live_session/{id}). Each acts on the caller's own request in the session,
// found by who they are: no route takes another person's.
//   GET /api/live_participation/{session_id}
//     {"participation": null or {id, status, requested_at, invited_at, on_stage_at,
//     closed_at}, "others_on_stage": [name], "consent": {text, version,
//     asks_to_confirm_adult}}. The names are there only while the caller is on stage.
//   POST /api/live_join_request {session_id, agrees_to_recording,
//     agrees_to_being_shown, confirms_adult, consent_version} -> the participation.
//     400 naming the box when one isn't true, or when the version isn't the current
//     one; 409 when they have asked already, were removed, or the session is over.
//   POST /api/live_join_cancel {session_id} -> the participation. Takes back the
//     request or turns the invitation down.
//   POST /api/live_stage_enter {session_id} -> the participation. The invited guest
//     comes on stage; 409 for anyone else.
//   POST /api/live_stage_leave {session_id} -> the participation.
//     Cancelling and leaving do the same thing, and are harmless when it's over
//     already. 404 for somebody who never asked.
// While the app's Live::WatchRoutesGate says the site's sessions are closed, the GET,
// the join request and entering the stage answer 404 to everyone, signed in or not,
// whatever was sent: nobody starts or goes on joining a session that can't be watched.
// Cancelling and leaving still work, so nobody is kept on camera, and so do the
// host's routes below, who can send anyone back.
//
// For the host (401 signed out, 403 without manage_videos or being an admin):
//   GET /api/live_participants/{session_id}
//     {"items": [{id, person_id, name, status, agreed_to_recording,
//     agreed_to_being_shown, confirmed_adult, consented_at, consent_version,
//     requested_at, invited_at, on_stage_at, closed_at}], "stage_limit": n}, in the
//     order they asked.
//   POST /api/live_participant_invite {id}: brings them on, 409 when the stage is full.
//   POST /api/live_participant_decline {id}: no to a request or an invitation.
//   POST /api/live_participant_send_back {id}: back to watching; they may ask again.
//   POST /api/live_participant_remove {id}: off, and not back on in this session.
//     Each -> {id, status}; 409 for a move that isn't allowed.
namespace Endpoints {

void RegisterLiveParticipationRoutes();

}  // namespace Endpoints
