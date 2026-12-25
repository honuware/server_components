#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

struct VideoTranscriptLine {
    int64_t startMs = 0;
    int64_t endMs = 0;
    std::string words;
};

// CRUD for `video_transcript_lines` (db_schema/video_transcripts.h). What a valid
// transcript is belongs to Video::TranscriptService, and who may read one to
// Video::VideoAccessPolicy.
class VideoTranscripts {
public:
    explicit VideoTranscripts(DatabaseHelper databaseHelper);

    // Puts these lines in place of all the video has, in one statement however
    // many there are. No lines leaves it without a transcript.
    void ReplaceForVideo(
        Transaction& transaction, int64_t videoId, std::string_view language,
        const std::vector<VideoTranscriptLine>& lines);

    // language, start_ms, end_ms and words, by when each line starts; lines that
    // start together are in the order they were given.
    KeyValueTableArray ListForVideo(Transaction& transaction, int64_t videoId) const;

    void DeleteForVideo(Transaction& transaction, int64_t videoId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
