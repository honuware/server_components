#include "business_logic/video/video_key_value_table.h"

#include <string_view>

#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/videos.h"

namespace Video {

namespace {

const std::string& Text(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

int64_t Number(const KeyValueTable& row, std::string_view column) {
    return std::stoll(Text(row, column));
}

std::optional<int64_t> OptionalNumber(const KeyValueTable& row, std::string_view column) {
    const std::string& text = Text(row, column);
    return text.empty() ? std::nullopt : std::optional<int64_t>(std::stoll(text));
}

}  // namespace

VideoRecord VideoFromKeyValueTable(const KeyValueTable& row) {
    VideoRecord video;
    video.id = Number(row, DbSchema::kVideosId);
    video.title = Text(row, DbSchema::kVideosTitle);
    video.description = Text(row, DbSchema::kVideosDescription);
    video.ownerPersonId = Number(row, DbSchema::kVideosOwnerPersonId);
    video.status = Text(row, DbSchema::kVideosStatus);
    video.visibility = Text(row, DbSchema::kVideosVisibility);
    video.durationMs = OptionalNumber(row, DbSchema::kVideosDurationMs);
    video.createdAtUs = Number(row, DbSchema::kVideosCreatedAt);
    video.updatedAtUs = Number(row, DbSchema::kVideosUpdatedAt);
    // A row read by a query from before these columns has neither.
    if (row.count(std::string(DbSchema::kVideosCategoryId)) != 0) {
        video.categoryId = OptionalNumber(row, DbSchema::kVideosCategoryId);
    }
    if (row.count(std::string(DbSchema::kVideosAddedAt)) != 0) {
        video.addedAtUs = OptionalNumber(row, DbSchema::kVideosAddedAt);
    }
    return video;
}

KeyValueTable VideoToKeyValueTable(const VideoRecord& video) {
    return {
        { std::string(DbSchema::kVideosTitle), video.title },
        { std::string(DbSchema::kVideosDescription), video.description },
        { std::string(DbSchema::kVideosOwnerPersonId), StringFromInt(video.ownerPersonId) },
        { std::string(DbSchema::kVideosStatus), video.status },
        { std::string(DbSchema::kVideosVisibility), video.visibility },
        { std::string(DbSchema::kVideosDurationMs),
          video.durationMs.has_value() ? StringFromInt(*video.durationMs) : std::string() },
    };
}

VideoSourceRecord VideoSourceFromKeyValueTable(const KeyValueTable& row) {
    VideoSourceRecord source;
    source.id = Number(row, DbSchema::kVideoSourcesId);
    source.videoId = Number(row, DbSchema::kVideoSourcesVideoId);
    source.provider = Text(row, DbSchema::kVideoSourcesProvider);
    source.externalRef = Text(row, DbSchema::kVideoSourcesExternalRef);
    source.mimeType = Text(row, DbSchema::kVideoSourcesMimeType);
    source.isPrimary = Text(row, DbSchema::kVideoSourcesIsPrimary) == "t";
    return source;
}

KeyValueTable VideoSourceToKeyValueTable(const VideoSourceRecord& source) {
    return {
        { std::string(DbSchema::kVideoSourcesVideoId), StringFromInt(source.videoId) },
        { std::string(DbSchema::kVideoSourcesProvider), source.provider },
        { std::string(DbSchema::kVideoSourcesExternalRef), source.externalRef },
        { std::string(DbSchema::kVideoSourcesMimeType), source.mimeType },
    };
}

ShareLinkRecord ShareLinkFromKeyValueTable(const KeyValueTable& row) {
    ShareLinkRecord link;
    link.id = Number(row, DbSchema::kVideoShareLinksId);
    link.videoId = Number(row, DbSchema::kVideoShareLinksVideoId);
    link.expiresAtUs = OptionalNumber(row, DbSchema::kVideoShareLinksExpiresAt);
    link.revokedAtUs = OptionalNumber(row, DbSchema::kVideoShareLinksRevokedAt);
    link.createdByPersonId = Number(row, DbSchema::kVideoShareLinksCreatedByPersonId);
    link.createdAtUs = Number(row, DbSchema::kVideoShareLinksCreatedAt);
    return link;
}

}  // namespace Video
