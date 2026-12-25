#pragma once

namespace Endpoints {

// The routes behind the videos page's filters (finding videos, 13.3 and 13.8).
// All are GETs, open to signed-out visitors as /api/videos is, and closed with
// it by the app's Video::WatchRoutesGate. Each counts only the videos the caller
// may be shown, by the rule /api/videos lists by.
//
// The stack is in the address:
//   stack   the levels, apart by ';': "instructor:3,4;category:1,2;tag:7;new;unwatched;saved".
//           At most 6 levels and 20 choices in one. Date is always last and
//           isn't written.
//   open    the group opened in each instructor, category or tag level so far:
//           "3;1".
//   year, month, day   the date opened so far, in the site's time zone.
//   search  words to find in titles, descriptions, tags, categories and
//           instructors' names; 100 characters at most.
// An unknown kind, ID or date is a 400 that names the problem. An ID the caller
// can see no video of is unknown.
//
//   GET /api/video_library_groups
//     {"kind", "groups": [{id, name, count}]}: the groups under what is opened.
//     kind is instructor, category or tag for the stack's next such level, and
//     year, month or day once every one is opened. A group with no videos is
//     left out.
//   GET /api/video_library_videos, also page and page_size as /api/videos
//     {"items": [...as /api/videos], "total"}: a page of the opened group, in
//     the order of the last tag level that keeps one, then newest added first.
//   GET /api/video_library_suggestions, also kind (instructor, category, tag),
//     text (what was typed) and limit (1 to 50, 20 without one)
//     {"items": [{id, name, count}], "total"}: the choices for one more level of
//     that kind. total is how many there are whatever was typed.
//   GET /api/video_library_continue
//     {"items": [...]}: what the caller started and didn't finish, last watched
//     first. Empty for a visitor.
//   GET /api/video_library_next?video_id=&tag_id=
//     {"items": [{tag: {id, name}, video: {...} or null}]}: the video after this
//     one under the tag, or under each tag it has a place in without tag_id.
//     404 for a video the caller may not watch.
void RegisterVideoLibraryRoutes();

}  // namespace Endpoints
