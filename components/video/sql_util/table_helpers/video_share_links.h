#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `video_share_links` (db_schema/video_share_links.h). How a token is
// made and hashed, and when a link still works, are Video::ShareLinkService's;
// this class only reads and writes rows. No row it returns holds the hash: a
// caller that finds a link by its hash already has it, and nobody else needs it.
class VideoShareLinks {
public:
    explicit VideoShareLinks(DatabaseHelper databaseHelper);
    VideoShareLinks(const VideoShareLinks&) = default;
    VideoShareLinks& operator=(const VideoShareLinks&) = default;
    ~VideoShareLinks() = default;

    // Stores a link and returns its ID. No `expiresAtUs` means it never expires.
    int64_t AddLink(
        Transaction& transaction,
        int64_t videoId,
        std::string_view tokenHash,
        std::optional<int64_t> expiresAtUs,
        int64_t createdByPersonId);

    // Each answers with the row, less its hash, or an empty table.
    KeyValueTable GetLink(Transaction& transaction, int64_t linkId) const;
    KeyValueTable FindByHash(Transaction& transaction, std::string_view tokenHash) const;

    // A video's links less their hashes, newest first.
    KeyValueTableArray ListForVideo(Transaction& transaction, int64_t videoId) const;

    // Changes when a link expires. Returns false when there's no such link.
    bool SetExpiresAt(
        Transaction& transaction, int64_t linkId, std::optional<int64_t> expiresAtUs);

    // Turns a link off for good. A second time keeps the first time's stamp.
    // Returns false when there's no such link.
    bool Revoke(Transaction& transaction, int64_t linkId);

    bool DeleteLink(Transaction& transaction, int64_t linkId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
