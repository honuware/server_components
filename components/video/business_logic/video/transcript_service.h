#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/video/video_library_service.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/video_transcripts.h"

namespace Video {

struct Transcript {
    // A language tag, "en" or "pt-BR"; "" when there are no lines.
    std::string language;
    std::vector<TableHelpers::VideoTranscriptLine> lines;
};

// What a video's transcript may be. Who may change or read one is the routes'
// question.
class TranscriptService {
public:
    // Eight hours at a line every second and a half.
    static constexpr size_t kMaxLines = 20000;
    static constexpr size_t kMaxLineLength = 1000;

    explicit TranscriptService(DatabaseHelper databaseHelper);

    // Puts this transcript in place of all the video has; one with no lines
    // leaves none, whatever its language. The lines may come in any order, and
    // may overlap: two people talk at once, and a voice-over is said over a
    // class. Invalid names the line at fault, and changes nothing.
    //
    // A line past the video's own length is kept. Whisper's last line and the
    // length YouTube rounds to rarely agree, and a transcript isn't worth
    // refusing for it.
    LibraryChange Replace(Transaction& transaction, int64_t videoId, const Transcript& transcript);

    // By when each line starts. No lines when the video has no transcript.
    Transcript Load(Transaction& transaction, int64_t videoId) const;

private:
    DatabaseHelper databaseHelper_;
};

// Whether it reads as a language tag: letters, then parts of letters and digits
// apart by hyphens, 35 characters at most.
bool IsLanguageTag(std::string_view text);

}  // namespace Video
