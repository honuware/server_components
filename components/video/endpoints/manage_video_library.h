#pragma once

namespace Endpoints {

// The categories and tags videos are filed under (finding videos, 13.3). Every
// route answers 401 signed out and 403 to anyone it isn't open to.
//
// Open to an admin or a holder of manage_videos, and for the two lists also to
// anyone who is an instructor of some video, whose form chooses from them:
//
//   GET /api/video_categories
//     {"items": [{id, name, sort_order, video_count}]}, in their order.
//   POST /api/video_category_save {id, name} -> {id}. Without an ID it adds one.
//     400 for a name another category has, whatever its capitals.
//   POST /api/video_categories_reorder {ids} -> {}. The whole order; 409 when
//     the IDs aren't exactly the categories there are.
//   POST /api/video_category_delete {id} -> {id}. 409 while a video is in it:
//     its videos are moved first.
//
//   GET /api/video_tags
//     {"items": [{id, name, video_count, ordered}]}, by name.
//   POST /api/video_tag_rename {id, name} -> {id}. 400 for a name another has.
//   POST /api/video_tag_merge {id, into_id} -> {id: into_id}. The videos of the
//     first go under the second, which keeps its order, and the first is deleted.
//   POST /api/video_tag_delete {id} -> {id}. Takes the tag off its videos.
//
//   GET /api/video_instructor_choices
//     {"items": [{person_id, name}]}, by name: who the app's
//     Video::VideoInstructorSource says can be an instructor. Empty for an app
//     that registered none. Names only.
//
// Open to them and to an instructor of a video that has the tag:
//
//   GET /api/video_tag_videos/{tag_id}
//     {"tag": {id, name}, "items": [{id, title, status, position}]}: every video
//     with the tag, those with a place first and in that order. position is null
//     for one without.
//   POST /api/video_tag_order_save {tag_id, video_ids} -> {id}. The order, whole.
//     409 with the list above when video_ids isn't exactly the tag's videos, so
//     a video someone just added isn't dropped from the order unseen.
//     {tag_id, ordered: false} instead takes the order off the tag.
void RegisterManageVideoLibraryRoutes();

}  // namespace Endpoints
