#pragma once

// The mailbox through which a guest's page, the host's page and the guest's own view
// connect to each other directly (WebRTC). Live::LiveSignalService has the rules.
// A page asks for its messages once a second while it connects and less often after.
//
// For the guest and the host, who are signed in. `as` says which of the two the
// caller is acting as: a guest has to be invited or on stage in the session, and the
// host has to have manage_videos (or be an admin). Everyone else gets 404, signed out
// or not, and so does a guest from the moment they leave, are declined or removed, or
// the session ends.
//   POST /api/live_signal {as: "guest", session_id, to: "host" | "view", kind, body}
//   POST /api/live_signal {as: "host", participant_id, kind, body}, to that guest
//     -> {id}. `kind` is "offer", "answer", "candidate" or "bye", and `body` is text of
//     up to 32 KB. A bye deletes what the two sent each other before it. 429 past 300
//     messages about one guest in a minute, or 300 waiting.
//   GET /api/live_signals?as=guest&session_id=<id>&after=<id>
//   GET /api/live_signals?as=host&session_id=<id>&after=<id>
//     {"items": [{id, participant_id, from, kind, body, created_at}]}: what came for the
//     caller after that message (0 or left out for all), oldest first, at most 100. The
//     host gets every guest's.
//   GET /api/live_connection_settings
//     {"ice_servers": [{urls: [url], username, credential}]}, ready for a browser's
//     RTCPeerConnection; no username or credential for a server that takes none. For
//     whoever may use the mailbox now, in any session.
//
// For a guest's view, a page with no sign-in. The host makes it a key, which goes in
// the X-Guest-View-Key header and never in an address, where a log would keep it.
//   POST /api/live_guest_view_key_create {participant_id} -> {key}
//     For the host: 401 signed out, 403 without manage_videos. The only answer that
//     ever holds the key. A new one stops the guest's old one. 404 for a guest who
//     isn't invited or on stage.
//   GET /api/live_view_signals?after=<id>, as above, from that one guest.
//   POST /api/live_view_signal {kind, body} -> {id}, to that one guest.
//   GET /api/live_view_connection_settings, as above.
//     404 for a key that doesn't work, or stopped working when its guest left or the
//     session ended; 429 for too many made-up keys from one address. They read no
//     session, so they need no CSRF token.
//
// None of these asks the app's Live::WatchRoutesGate. The mailbox is only for a guest
// the host has invited and for the host; with the sessions closed nobody new is
// invited through the viewer's routes, and the host ends what is going on.
namespace Endpoints {

inline constexpr const char* kGuestViewKeyHeader = "X-Guest-View-Key";

void RegisterLiveSignalRoutes();

}  // namespace Endpoints
