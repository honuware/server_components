#include "business_logic/video/playback_resolver.h"

#include "db_schema/video_sources.h"
#include "sql_util/table_helpers/video_sources.h"
#include "util/video_address.h"

namespace Video {

PlaybackResolver::PlaybackResolver(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

PlaybackDescriptor PlaybackResolver::ResolveVideo(Transaction& transaction, int64_t videoId) const {
    const KeyValueTable row =
        TableHelpers::VideoSources(databaseHelper_).GetPrimary(transaction, videoId);
    return row.empty() ? PlaybackDescriptor() : Resolve(VideoSourceFromKeyValueTable(row));
}

PlaybackDescriptor PlaybackResolver::Resolve(const VideoSourceRecord& source) {
    PlaybackDescriptor playback;
    if (source.provider == DbSchema::kVideoProviderYouTube) {
        if (Util::IsYouTubeVideoId(source.externalRef)) {
            playback.kind = kPlaybackKindYouTube;
            playback.youtubeId = source.externalRef;
        }
    } else if (source.provider == DbSchema::kVideoProviderFile) {
        const Util::VideoAddress address = Util::ParseVideoAddress(source.externalRef);
        if (address.kind == Util::VideoAddress::Kind::File) {
            playback.kind = kPlaybackKindFile;
            // The address and type just worked out, not the stored ones.
            playback.url = address.url;
            playback.mimeType = address.mimeType;
        }
    }
    return playback;
}

std::string PlaybackResolver::SourceAddress(const VideoSourceRecord& source) {
    const PlaybackDescriptor playback = Resolve(source);
    if (playback.kind == kPlaybackKindYouTube) {
        return "https://www.youtube.com/watch?v=" + playback.youtubeId;
    }
    return playback.url;
}

}  // namespace Video
