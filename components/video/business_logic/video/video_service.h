#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "business_logic/video/video_instructor_source.h"
#include "business_logic/video/video_key_value_table.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

// A video as the managing page sends it, whole. An update replaces everything
// here, so a description, length or permission list left out is cleared.
struct VideoInput {
    std::string title;
    std::string description;
    std::string sourceUrl;  // as pasted
    std::string status;
    std::string visibility;
    std::vector<int64_t> permissionIds;
    std::optional<int64_t> durationMs;

    // How the video is filed (finding videos). Unlike the fields above, one that
    // isn't given is left alone: the creator app publishes through the same
    // routes and doesn't know these.
    std::optional<std::vector<int64_t>> instructorPersonIds;
    // With setsCategory, an empty categoryId takes the video out of its category.
    bool setsCategory = false;
    std::optional<int64_t> categoryId;
    // A tag that doesn't exist yet is made.
    std::optional<std::vector<std::string>> tagNames;
};

struct SaveVideoResult {
    enum class Outcome { Saved, NotFound, Invalid };

    Outcome outcome = Outcome::Saved;
    int64_t id = 0;
    // For Invalid: the field at fault and what to tell the person.
    std::string field;
    std::string message;
};

// Creates, changes and deletes videos, with the rules a video has to meet. Who
// may do so is the routes' question.
class VideoService {
public:
    // In characters, not bytes.
    static constexpr size_t kMaxTitleLength = 200;
    static constexpr size_t kMaxDescriptionLength = 5000;
    static constexpr size_t kMaxTagLength = 50;
    static constexpr size_t kMaxTagsPerVideo = 30;
    static constexpr size_t kMaxInstructorsPerVideo = 20;

    // `instructorSource` says who can be added as an instructor; with none,
    // nobody can. A video keeps the instructors it has either way.
    explicit VideoService(
        DatabaseHelper databaseHelper, const VideoInstructorSource* instructorSource = nullptr);

    // Nothing is written unless the outcome is Saved. A video that is `ready`
    // for the first time gets its added_at, which nothing changes afterwards.
    SaveVideoResult Create(Transaction& transaction, const VideoInput& input, int64_t ownerPersonId);
    // Keeps the owner. A new address becomes the primary source and the old one
    // stays as another source of the video.
    SaveVideoResult Update(Transaction& transaction, int64_t videoId, const VideoInput& input);

    // Deletes the video, what hangs off it, and its poster, which no foreign key
    // reaches. False when there's no such video.
    bool Delete(Transaction& transaction, int64_t videoId);

    // The video with its permission IDs, or empty.
    std::optional<VideoRecord> Load(Transaction& transaction, int64_t videoId) const;

private:
    DatabaseHelper databaseHelper_;
    const VideoInstructorSource* instructorSource_ = nullptr;
};

}  // namespace Video
