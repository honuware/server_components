#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/video/video_key_value_table.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

// The token goes to the person who asked for the link and nowhere else. It is
// never stored, logged or shown again: whoever has it can watch the video.
struct CreatedShareLink {
    int64_t id = 0;
    std::string token;
};

// Links that open one video for anyone who has them.
class ShareLinkService {
public:
    static constexpr int64_t kMaxExpiresInDays = 3650;

    explicit ShareLinkService(DatabaseHelper databaseHelper);

    // Makes a link. 0 days means it never expires. Empty when there's no such
    // video. The video may still be private or a draft: the link starts working
    // when the video does. Throws std::invalid_argument for a number of days
    // outside 0 to kMaxExpiresInDays, which the caller checks.
    std::optional<CreatedShareLink> Create(
        Transaction& transaction, int64_t videoId, int64_t expiresInDays, int64_t createdByPersonId);

    // The video a token opens, now. Empty for an unknown token, an expired or
    // revoked link, and a video no link opens (private, draft, archived), with
    // nothing to tell the caller which it was.
    std::optional<VideoRecord> FindVideo(Transaction& transaction, std::string_view token) const;

    // Turns a link off for good. False when there's no such link; true for one
    // that was off already.
    bool Revoke(Transaction& transaction, int64_t linkId);

    // A video's links, newest first.
    std::vector<ShareLinkRecord> List(Transaction& transaction, int64_t videoId) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Video
