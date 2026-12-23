#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "business_logic/video/video_key_value_table.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

inline constexpr std::string_view kPlaybackKindYouTube = "youtube";
inline constexpr std::string_view kPlaybackKindFile = "file";
// Nothing to play: no source, one that doesn't check out, or a kind of source
// this server can't play yet. The page says the video can't be played.
inline constexpr std::string_view kPlaybackKindNone = "none";

// How a page plays a video. Only what `kind` needs is set.
struct PlaybackDescriptor {
    std::string kind = std::string(kPlaybackKindNone);
    std::string youtubeId;
    std::string url;
    std::string mimeType;
};

class PlaybackResolver {
public:
    explicit PlaybackResolver(DatabaseHelper databaseHelper);

    // The video's primary source, ready to play.
    PlaybackDescriptor ResolveVideo(Transaction& transaction, int64_t videoId) const;

    // Checks the stored ID or address with Util::ParseVideoAddress's rules once
    // more: a row can have been written by the raw table editor or an import,
    // and this ends up in an iframe or a <video>.
    static PlaybackDescriptor Resolve(const VideoSourceRecord& source);

    // An address somebody could paste to get this source again, for the managing
    // page. Empty when the stored one doesn't check out.
    static std::string SourceAddress(const VideoSourceRecord& source);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Video
