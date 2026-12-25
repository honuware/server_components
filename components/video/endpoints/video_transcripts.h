#pragma once

namespace Endpoints {

// What is said in the videos: a transcript for each, and a search across them.
// endpoints/example_files/ has a request and an answer of each shape, which the
// tests here hold the routes to and which the creator app and the player test
// their own side against.
//
//   POST /api/video_transcript_save {video_id, language, lines: [{start_ms,
//     end_ms, text}]} -> {id}, the video's. Puts these in place of all the video
//     has; [] leaves none, and needs no language. The lines may come in any
//     order and may overlap. For the people who may edit the video: an admin, a
//     holder of manage_videos and an instructor of it. 401 signed out, 403 for
//     anyone else, 400 naming the field, 404 for no such video.
//
//   GET /api/video_transcript?video_id=
//     {video_id, language, lines: [{start_ms, end_ms, text}]}, by when each line
//     starts. A video without a transcript has a null language and no lines. 404
//     for a video the caller may not watch, by the check GET /api/video/{id}
//     makes, the same as for one that doesn't exist. A share link doesn't open
//     it: its video plays without a transcript.
//
//   GET /api/video_transcript_search?q=
//     {"items": [{video: {...as /api/videos}, language, start_ms, end_ms, text}],
//     "total"}: the lines with every word of q, from the videos the caller is
//     offered by /api/videos. Each video's first line comes before any video's
//     second. total counts the lines past the limit too. 400 for a q that is
//     missing, too long or has no word in it. The limits are the app's
//     (Video::VideoLibrarySettings).
//     A search that finds nothing is counted, so ask when somebody has finished
//     typing, not at every key.
//
//   GET /api/video_search_totals
//     {"items": [{words, count, last_day}], "total", "kept_days"}: the searches
//     that found nothing, most frequent first, 200 at most; total is how many
//     different ones there are. Never who searched: nobody keeps that. For people
//     who manage videos: 401 signed out, 403 for anyone else.
//
// The two that anyone may call answer 404 while the app's Video::WatchRoutesGate
// says the videos are closed, and then no search is counted.
void RegisterVideoTranscriptRoutes();

}  // namespace Endpoints
