#include "business_logic/video/share_link_service.h"

#include <cstddef>
#include <stdexcept>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/video/video_access_policy.h"
#include "sql_util/table_helpers/video_share_links.h"
#include "sql_util/table_helpers/videos.h"
#include "util/clock.h"

namespace Video {

namespace {

constexpr size_t kTokenBytes = 32;
// Far more than a token's length; anything longer isn't one, and isn't hashed.
constexpr size_t kMaxTokenLength = 256;
constexpr int64_t kMicrosecondsPerDay = 24LL * 60LL * 60LL * 1000000LL;

// A plain hash is enough: the token is 32 random bytes, so there's nothing to
// guess, unlike a password.
std::string HashToken(std::string_view token) {
    const std::byte* bytes = reinterpret_cast<const std::byte*>(token.data());
    return Auth::AuthHelper().HashBinary(Blob(bytes, bytes + token.size()));
}

}  // namespace

ShareLinkService::ShareLinkService(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

std::optional<CreatedShareLink> ShareLinkService::Create(
    Transaction& transaction, int64_t videoId, int64_t expiresInDays, int64_t createdByPersonId) {
    if (expiresInDays < 0 || expiresInDays > kMaxExpiresInDays) {
        throw std::invalid_argument("ShareLinkService::Create - expiresInDays is out of range");
    }
    if (TableHelpers::Videos(databaseHelper_).GetVideo(transaction, videoId).empty()) {
        return std::nullopt;
    }
    Auth::AuthHelper authHelper;
    CreatedShareLink link;
    link.token = authHelper.Base64Encode(authHelper.RandomBytes(kTokenBytes));
    std::optional<int64_t> expiresAtUs;
    if (expiresInDays > 0) {
        expiresAtUs = Util::NowUs() + expiresInDays * kMicrosecondsPerDay;
    }
    link.id = TableHelpers::VideoShareLinks(databaseHelper_).AddLink(
        transaction, videoId, HashToken(link.token), expiresAtUs, createdByPersonId);
    return link;
}

std::optional<VideoRecord> ShareLinkService::FindVideo(
    Transaction& transaction, std::string_view token) const {
    if (token.empty() || token.size() > kMaxTokenLength) {
        return std::nullopt;
    }
    const KeyValueTable linkRow =
        TableHelpers::VideoShareLinks(databaseHelper_).FindByHash(transaction, HashToken(token));
    if (linkRow.empty()) {
        return std::nullopt;
    }
    const ShareLinkRecord link = ShareLinkFromKeyValueTable(linkRow);
    if (link.revokedAtUs.has_value()
        || (link.expiresAtUs.has_value() && *link.expiresAtUs <= Util::NowUs())) {
        return std::nullopt;
    }
    const VideoRecord video = VideoFromKeyValueTable(
        TableHelpers::Videos(databaseHelper_).GetVideo(transaction, link.videoId));
    if (!VideoAccessPolicy::CanViewThroughShareLink(video)) {
        return std::nullopt;
    }
    return video;
}

bool ShareLinkService::Revoke(Transaction& transaction, int64_t linkId) {
    return TableHelpers::VideoShareLinks(databaseHelper_).Revoke(transaction, linkId);
}

std::vector<ShareLinkRecord> ShareLinkService::List(Transaction& transaction, int64_t videoId) const {
    std::vector<ShareLinkRecord> links;
    for (const KeyValueTable& row :
         TableHelpers::VideoShareLinks(databaseHelper_).ListForVideo(transaction, videoId)) {
        links.push_back(ShareLinkFromKeyValueTable(row));
    }
    return links;
}

}  // namespace Video
