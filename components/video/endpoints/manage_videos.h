#pragma once

namespace Endpoints {

// The routes the page that manages videos calls. Every one answers 401 signed
// out and 403 to anyone who is neither an admin nor a holder of manage_videos,
// and 404 (the watching routes' own) for a video that doesn't exist.
//
//   GET /api/manage_videos
//     {"items": [...]}, every video, newest first: the fields of /api/videos and
//     status, source_url (an address to paste, "" when the stored one doesn't
//     check out), permission_ids, created_at and updated_at (microseconds).
//
//   POST /api/video_create {title, description, source_url, status, visibility,
//     permission_ids, duration_ms} -> {id}. The caller becomes its owner.
//   POST /api/video_update, the same fields and id -> {id}. It replaces the
//     video whole: a description, length or permission list left out is cleared.
//     Both answer 400 naming the field when something is wrong
//     (Video::VideoService has the rules).
//     Both also take how the video is filed: instructor_person_ids (people the
//     app's Video::VideoInstructorSource offers, or ones the video already
//     has), category_id (null for none) and tag_names (a tag that doesn't exist
//     is made). Unlike the fields above, one that is left out is left alone: the
//     creator app publishes through these routes and doesn't know them.
//     /api/manage_videos gives them back as /api/videos does.
//     video_update is also open to an instructor of the video, who has no
//     manage_videos: they may change its title, description, category and tags.
//     Its status, visibility, permission_ids, source_url, duration_ms and
//     instructor_person_ids are refused with a 403 when they differ from what
//     the video has, and kept when left out. Anyone else gets the 403 above.
//   POST /api/video_delete {id} -> {id}
//
//   POST /api/video_share_link_create {video_id, expires_in_days} -> {id, token}
//     0 days means never. The only answer that ever holds the token.
//   POST /api/video_share_link_revoke {id} -> {id}; 404 for an unknown link.
//   GET /api/video_share_links/{video_id}
//     {"items": [{id, video_id, expires_at, revoked_at, created_by_person_id,
//     created_at}]}, newest first; never a token or its hash.
//
// Whoever manages videos may also choose from the permissions, by name, through
// the framework's /api/get_fk_options and /api/resolve_fk_display: the form's
// "People with a permission" needs the list. They can't change a permission.
void RegisterManageVideosRoutes();

}  // namespace Endpoints
