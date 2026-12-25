# Example requests and answers of the transcript routes

One file for each shape in `endpoints/video_transcripts.h`, which owns them. The
creator app sends transcripts and the shared player reads them, each in a
repository of its own: they keep a copy of the files they use, and test their side
on it. The tests here (`video_transcripts_test.cpp`) send every `*_request.json`
to the real routes and hold their answers to every `*_answer.json`, so a shape
can't change here without its file changing too.

IDs and times are made up. The tests put the real ones in their place and compare
everything else.

| File | Route |
| --- | --- |
| `video_transcript_save_request.json` | `POST /api/video_transcript_save`. It answers `{"id": <the video's>}` |
| `video_transcript_clear_request.json` | The same route, to leave the video without a transcript |
| `video_transcript_answer.json` | `GET /api/video_transcript?video_id=7`, once the first request was sent |
| `video_transcript_none_answer.json` | The same route for a video that has no transcript |
| `video_transcript_search_answer.json` | `GET /api/video_transcript_search?q=hollow%20body`, asked by a visitor. Someone signed in also gets `saved`, `finished` and `position_ms` in each `video`, as from `GET /api/videos` |
| `video_transcript_search_none_answer.json` | The same route when nothing is found |
| `video_search_totals_answer.json` | `GET /api/video_search_totals` |
