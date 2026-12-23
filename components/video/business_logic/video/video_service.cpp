#include "business_logic/video/video_service.h"

#include <algorithm>
#include <array>
#include <set>
#include <string_view>
#include <utility>

#include "business_logic/images/image_helper.h"
#include "db_schema/video_access_permissions.h"
#include "db_schema/video_sources.h"
#include "db_schema/videos.h"
#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/videos.h"
#include "util/video_address.h"

namespace Video {

namespace {

constexpr std::array kStatuses = {
    DbSchema::kVideoStatusDraft, DbSchema::kVideoStatusReady, DbSchema::kVideoStatusArchived };
constexpr std::array kVisibilities = {
    DbSchema::kVideoVisibilityPrivate, DbSchema::kVideoVisibilityLink,
    DbSchema::kVideoVisibilitySignedIn, DbSchema::kVideoVisibilityPermission,
    DbSchema::kVideoVisibilityPublic };

std::string Trimmed(const std::string& text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const size_t first = text.find_first_not_of(kSpace);
    return first == std::string::npos
        ? std::string() : text.substr(first, text.find_last_not_of(kSpace) - first + 1);
}

// Characters of UTF-8 text: every byte but the ones that continue a character.
size_t CharacterCount(std::string_view text) {
    return static_cast<size_t>(std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    }));
}

// Postgres refuses a NUL, and no other control character belongs in a title. A
// description may have line breaks and tabs.
bool HasControlCharacter(std::string_view text, std::string_view allowed) {
    return std::any_of(text.begin(), text.end(), [&](char c) {
        const unsigned char byte = static_cast<unsigned char>(c);
        return (byte < 0x20 || byte == 0x7f) && allowed.find(c) == std::string_view::npos;
    });
}

struct CheckedVideo {
    VideoRecord video;
    VideoSourceRecord source;
};

SaveVideoResult Invalid(std::string field, std::string message) {
    SaveVideoResult result;
    result.outcome = SaveVideoResult::Outcome::Invalid;
    result.field = std::move(field);
    result.message = std::move(message);
    return result;
}

bool AllPermissionsExist(Transaction& transaction, const std::set<int64_t>& ids) {
    for (int64_t id : ids) {
        if (transaction.RunSqlStatementReturningKeyValueTableArray(
                "SELECT id FROM permissions WHERE id = $1::bigint", StringFromInt(id)).empty()) {
            return false;
        }
    }
    return true;
}

// Fills `checked` when the outcome is Saved.
SaveVideoResult Check(Transaction& transaction, const VideoInput& input, CheckedVideo& checked) {
    const std::string title = Trimmed(input.title);
    if (title.empty()) {
        return Invalid("title", "Give the video a title.");
    }
    if (CharacterCount(title) > VideoService::kMaxTitleLength) {
        return Invalid("title", "The title is too long: 200 characters at most.");
    }
    if (HasControlCharacter(title, "")) {
        return Invalid("title", "The title has a character that can't be saved.");
    }
    if (CharacterCount(input.description) > VideoService::kMaxDescriptionLength) {
        return Invalid("description", "The description is too long: 5000 characters at most.");
    }
    if (HasControlCharacter(input.description, "\t\r\n")) {
        return Invalid("description", "The description has a character that can't be saved.");
    }
    const Util::VideoAddress address = Util::ParseVideoAddress(input.sourceUrl);
    if (address.kind == Util::VideoAddress::Kind::Invalid) {
        return Invalid("source_url",
            "Paste a YouTube link (youtube.com/watch, youtu.be or a Short) or a direct "
            "https link to an .mp4, .webm or .ogg file.");
    }
    if (std::find(kStatuses.begin(), kStatuses.end(), input.status) == kStatuses.end()) {
        return Invalid("status", "The status is draft, ready or archived.");
    }
    if (std::find(kVisibilities.begin(), kVisibilities.end(), input.visibility)
        == kVisibilities.end()) {
        return Invalid("visibility",
            "Who can watch is private, link, signed_in, permission or public.");
    }
    const std::set<int64_t> permissionIds(input.permissionIds.begin(), input.permissionIds.end());
    if (input.visibility == DbSchema::kVideoVisibilityPermission) {
        if (permissionIds.empty()) {
            return Invalid("permission_ids", "Choose at least one permission that can watch.");
        }
        if (!AllPermissionsExist(transaction, permissionIds)) {
            return Invalid("permission_ids", "One of the permissions doesn't exist.");
        }
    } else if (!permissionIds.empty()) {
        // Refused rather than ignored: whoever sent it thinks it limits the video.
        return Invalid("permission_ids", "Permissions go only with the permission visibility.");
    }
    if (input.durationMs.has_value() && *input.durationMs < 0) {
        return Invalid("duration_ms", "The length can't be negative.");
    }

    checked.video.title = title;
    checked.video.description = input.description;
    checked.video.status = input.status;
    checked.video.visibility = input.visibility;
    checked.video.durationMs = input.durationMs;
    checked.video.permissionIds.assign(permissionIds.begin(), permissionIds.end());
    if (address.kind == Util::VideoAddress::Kind::YouTube) {
        checked.source.provider = DbSchema::kVideoProviderYouTube;
        checked.source.externalRef = address.youtubeId;
    } else {
        checked.source.provider = DbSchema::kVideoProviderFile;
        checked.source.externalRef = address.url;
        checked.source.mimeType = address.mimeType;
    }
    return {};
}

// Makes `source` the one that plays, reusing the row when the video has had this
// address before.
void SavePrimarySource(
    Transaction& transaction, DatabaseHelper databaseHelper, const VideoSourceRecord& source) {
    TableHelpers::VideoSources sources(databaseHelper);
    int64_t sourceId = 0;
    for (const KeyValueTable& row : sources.ListForVideo(transaction, source.videoId)) {
        const VideoSourceRecord existing = VideoSourceFromKeyValueTable(row);
        if (existing.provider == source.provider && existing.externalRef == source.externalRef) {
            if (existing.isPrimary) {
                return;
            }
            sourceId = existing.id;
        }
    }
    if (sourceId == 0) {
        sourceId = sources.AddSource(transaction, VideoSourceToKeyValueTable(source));
    }
    sources.SetPrimary(transaction, source.videoId, sourceId);
}

}  // namespace

VideoService::VideoService(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

SaveVideoResult VideoService::Create(
    Transaction& transaction, const VideoInput& input, int64_t ownerPersonId) {
    CheckedVideo checked;
    SaveVideoResult result = Check(transaction, input, checked);
    if (result.outcome != SaveVideoResult::Outcome::Saved) {
        return result;
    }
    checked.video.ownerPersonId = ownerPersonId;
    result.id = TableHelpers::Videos(databaseHelper_)
        .AddVideo(transaction, VideoToKeyValueTable(checked.video));
    TableHelpers::VideoAccessPermissions(databaseHelper_)
        .Replace(transaction, result.id, checked.video.permissionIds);
    checked.source.videoId = result.id;
    SavePrimarySource(transaction, databaseHelper_, checked.source);
    return result;
}

SaveVideoResult VideoService::Update(
    Transaction& transaction, int64_t videoId, const VideoInput& input) {
    TableHelpers::Videos videos(databaseHelper_);
    // Before the checks, so a video that's gone says so whatever else is wrong.
    if (videos.GetVideo(transaction, videoId).empty()) {
        SaveVideoResult result;
        result.outcome = SaveVideoResult::Outcome::NotFound;
        return result;
    }
    CheckedVideo checked;
    SaveVideoResult result = Check(transaction, input, checked);
    if (result.outcome != SaveVideoResult::Outcome::Saved) {
        return result;
    }
    KeyValueTable changes = VideoToKeyValueTable(checked.video);
    changes.erase(std::string(DbSchema::kVideosOwnerPersonId));
    videos.UpdateVideo(transaction, videoId, changes);
    TableHelpers::VideoAccessPermissions(databaseHelper_)
        .Replace(transaction, videoId, checked.video.permissionIds);
    checked.source.videoId = videoId;
    SavePrimarySource(transaction, databaseHelper_, checked.source);
    result.id = videoId;
    return result;
}

bool VideoService::Delete(Transaction& transaction, int64_t videoId) {
    if (!TableHelpers::Videos(databaseHelper_).DeleteVideo(transaction, videoId)) {
        return false;
    }
    Images::ImageHelper(databaseHelper_)
        .DeletePhotoForItem(transaction, DbSchema::kVideosTable, videoId);
    return true;
}

std::optional<VideoRecord> VideoService::Load(Transaction& transaction, int64_t videoId) const {
    const KeyValueTable row = TableHelpers::Videos(databaseHelper_).GetVideo(transaction, videoId);
    if (row.empty()) {
        return std::nullopt;
    }
    VideoRecord video = VideoFromKeyValueTable(row);
    for (const KeyValueTable& listed :
         TableHelpers::VideoAccessPermissions(databaseHelper_).ListForVideo(transaction, videoId)) {
        video.permissionIds.push_back(
            std::stoll(listed.at(std::string(DbSchema::kVideoAccessPermissionsPermissionId))));
    }
    return video;
}

}  // namespace Video
