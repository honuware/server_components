#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "util/types.h"

// The video tables' rows as structs, and back. The table helpers speak
// KeyValueTable, where everything is text and a null reads back as "".
namespace Video {

struct VideoRecord {
    int64_t id = 0;
    std::string title;
    std::string description;
    int64_t ownerPersonId = 0;
    std::string status;      // DbSchema::kVideoStatus...
    std::string visibility;  // DbSchema::kVideoVisibility...
    std::optional<int64_t> durationMs;
    int64_t createdAtUs = 0;
    int64_t updatedAtUs = 0;
    std::optional<int64_t> categoryId;
    // When it first became `ready`; empty for a video that never has.
    std::optional<int64_t> addedAtUs;
    // From video_access_permissions, not a column of the video's own.
    std::vector<int64_t> permissionIds;
};

struct VideoSourceRecord {
    int64_t id = 0;
    int64_t videoId = 0;
    std::string provider;     // DbSchema::kVideoProvider...
    std::string externalRef;  // the provider's ID, or the address
    std::string mimeType;
    bool isPrimary = false;
};

// Never holds the token or its hash: the table helper doesn't read the hash.
struct ShareLinkRecord {
    int64_t id = 0;
    int64_t videoId = 0;
    std::optional<int64_t> expiresAtUs;  // empty: never
    std::optional<int64_t> revokedAtUs;
    int64_t createdByPersonId = 0;
    int64_t createdAtUs = 0;
};

VideoRecord VideoFromKeyValueTable(const KeyValueTable& row);

// The columns every save sets. The ID and the times are the database's, the
// permissions are another table's, and the category is set only by a save that
// names one (Video::VideoService).
KeyValueTable VideoToKeyValueTable(const VideoRecord& video);

VideoSourceRecord VideoSourceFromKeyValueTable(const KeyValueTable& row);
// All but the ID and the primary mark, which only VideoSources::SetPrimary moves.
KeyValueTable VideoSourceToKeyValueTable(const VideoSourceRecord& source);

ShareLinkRecord ShareLinkFromKeyValueTable(const KeyValueTable& row);

}  // namespace Video
