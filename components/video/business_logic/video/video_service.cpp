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
#include "business_logic/video/text_rules.h"
#include "db_schema/video_library.h"
#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_categories.h"
#include "sql_util/table_helpers/video_instructors.h"
#include "sql_util/table_helpers/video_tags.h"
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

// Whether Postgres will take the text as UTF-8. It refuses a sequence that is cut
// short or longer than its character needs, anything past U+10FFFF, and a
// surrogate, which is what the JSON parser makes of each half of an escaped emoji.
bool IsUtf8(std::string_view text) {
    const auto byteAt = [&](size_t at) { return static_cast<unsigned char>(text[at]); };
    size_t length = 0;
    for (size_t at = 0; at < text.size(); at += length) {
        const unsigned char lead = byteAt(at);
        if (lead < 0x80) {
            length = 1;
            continue;
        }
        if (lead < 0xC2 || lead > 0xF4) {
            return false;
        }
        length = lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        if (text.size() - at < length) {
            return false;
        }
        for (size_t next = at + 1; next < at + length; ++next) {
            if ((byteAt(next) & 0xC0) != 0x80) {
                return false;
            }
        }
        const unsigned char second = byteAt(at + 1);
        if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F)
            || (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F)) {
            return false;
        }
    }
    return true;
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
    const std::string title = Trimmed(std::string_view(input.title));
    if (title.empty()) {
        return Invalid("title", "Give the video a title.");
    }
    if (CharacterCount(title) > VideoService::kMaxTitleLength) {
        return Invalid("title", "The title is too long: 200 characters at most.");
    }
    if (!IsUtf8(title) || HasControlCharacter(title, "")) {
        return Invalid("title", "The title has a character that can't be saved.");
    }
    if (CharacterCount(input.description) > VideoService::kMaxDescriptionLength) {
        return Invalid("description", "The description is too long: 5000 characters at most.");
    }
    if (!IsUtf8(input.description) || HasControlCharacter(input.description, "\t\r\n")) {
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

// How the video is to be filed, checked. Each part is empty when the save
// doesn't name it.
struct CheckedFiling {
    std::optional<std::vector<int64_t>> instructorPersonIds;
    std::optional<std::vector<std::string>> tagNames;
};

// `videoId` is 0 for a video that's being made. Locks the category it names
// until the transaction ends, so it can't be deleted from under the save.
SaveVideoResult CheckFiling(
    Transaction& transaction, DatabaseHelper databaseHelper,
    const VideoInstructorSource* instructorSource, const VideoInput& input, int64_t videoId,
    CheckedFiling& checked) {
    if (input.instructorPersonIds.has_value()) {
        const std::vector<int64_t>& ids = *input.instructorPersonIds;
        if (std::set<int64_t>(ids.begin(), ids.end()).size() > VideoService::kMaxInstructorsPerVideo) {
            return Invalid("instructor_person_ids", "A video has 20 instructors at most.");
        }
        std::set<int64_t> allowed;
        if (videoId != 0) {
            for (int64_t id : TableHelpers::VideoInstructors(databaseHelper)
                     .ListPersonIds(transaction, videoId)) {
                allowed.insert(id);
            }
        }
        if (instructorSource != nullptr && !ids.empty()) {
            for (int64_t id : instructorSource->GetInstructorPersonIds(transaction, databaseHelper)) {
                allowed.insert(id);
            }
        }
        for (int64_t id : ids) {
            if (allowed.count(id) == 0) {
                return Invalid("instructor_person_ids",
                    "One of the people can't be an instructor of a video.");
            }
        }
        checked.instructorPersonIds = ids;
    }
    if (input.setsCategory && input.categoryId.has_value()
        && !TableHelpers::VideoCategories(databaseHelper)
                .LockCategory(transaction, *input.categoryId)) {
        return Invalid("category_id", "There is no such category.");
    }
    if (input.tagNames.has_value()) {
        if (input.tagNames->size() > VideoService::kMaxTagsPerVideo) {
            return Invalid("tag_names", "A video has 30 tags at most.");
        }
        std::vector<std::string> names;
        for (const std::string& given : *input.tagNames) {
            const std::string name = Trimmed(std::string_view(given));
            if (name.empty()) {
                return Invalid("tag_names", "A tag needs a name.");
            }
            switch (CheckText(name, VideoService::kMaxTagLength, LineBreaks::Refused)) {
                case TextProblem::None:
                    break;
                case TextProblem::TooLong:
                    return Invalid("tag_names", "A tag is too long: 50 characters at most.");
                case TextProblem::BadCharacter:
                    return Invalid("tag_names", "A tag has a character that can't be saved.");
            }
            names.push_back(name);
        }
        checked.tagNames = std::move(names);
    }
    return {};
}

void SaveFiling(
    Transaction& transaction, DatabaseHelper databaseHelper, const VideoInput& input,
    int64_t videoId, const CheckedFiling& checked) {
    if (checked.instructorPersonIds.has_value()) {
        TableHelpers::VideoInstructors(databaseHelper)
            .Replace(transaction, videoId, *checked.instructorPersonIds);
    }
    if (input.setsCategory) {
        // Apart from the save's other columns: a title of "" there would be a
        // title, and here an empty value is how a category is cleared.
        transaction.RunSqlStatement(
            "UPDATE videos SET category_id = NULLIF($2, '')::bigint WHERE id = $1::bigint",
            StringFromInt(videoId),
            input.categoryId.has_value() ? StringFromInt(*input.categoryId) : std::string());
    }
    if (checked.tagNames.has_value()) {
        TableHelpers::VideoTags tags(databaseHelper);
        std::vector<int64_t> tagIds;
        for (const std::string& name : *checked.tagNames) {
            tagIds.push_back(tags.FindOrCreate(transaction, name));
        }
        tags.ReplaceForVideo(transaction, videoId, tagIds);
    }
    // The first time it's on the site, and never again.
    transaction.RunSqlStatement(
        "UPDATE videos SET added_at = now_us() "
        "WHERE id = $1::bigint AND added_at IS NULL AND status = 'ready'",
        StringFromInt(videoId));
}

}  // namespace

VideoService::VideoService(
    DatabaseHelper databaseHelper, const VideoInstructorSource* instructorSource)
    : databaseHelper_(databaseHelper), instructorSource_(instructorSource) {}

SaveVideoResult VideoService::Create(
    Transaction& transaction, const VideoInput& input, int64_t ownerPersonId) {
    CheckedVideo checked;
    SaveVideoResult result = Check(transaction, input, checked);
    if (result.outcome != SaveVideoResult::Outcome::Saved) {
        return result;
    }
    CheckedFiling filing;
    result = CheckFiling(transaction, databaseHelper_, instructorSource_, input, 0, filing);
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
    SaveFiling(transaction, databaseHelper_, input, result.id, filing);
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
    CheckedFiling filing;
    result = CheckFiling(transaction, databaseHelper_, instructorSource_, input, videoId, filing);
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
    SaveFiling(transaction, databaseHelper_, input, videoId, filing);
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
