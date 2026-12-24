#include "business_logic/video/video_details.h"

#include "sql_util/table_helpers/video_instructors.h"
#include "sql_util/table_helpers/video_saves.h"
#include "sql_util/table_helpers/video_tags.h"
#include "sql_util/table_helpers/video_watches.h"
#include "sql_util/table_helpers/videos.h"

namespace Video {

std::map<int64_t, VideoDetails> LoadVideoDetails(
    Transaction& transaction, DatabaseHelper databaseHelper,
    const std::vector<int64_t>& videoIds, std::optional<int64_t> viewerPersonId) {
    std::map<int64_t, VideoDetails> details;
    if (videoIds.empty()) {
        return details;
    }
    for (int64_t id : videoIds) {
        details[id];
    }
    for (const KeyValueTable& row :
         TableHelpers::VideoInstructors(databaseHelper).ListForVideos(transaction, videoIds)) {
        details[std::stoll(row.at("video_id"))].instructors.push_back(
            { std::stoll(row.at("person_id")), row.at("name") });
    }
    for (const KeyValueTable& row :
         TableHelpers::VideoTags(databaseHelper).ListForVideos(transaction, videoIds)) {
        details[std::stoll(row.at("video_id"))].tags.push_back(
            { std::stoll(row.at("tag_id")), row.at("name") });
    }
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT v.id AS video_id, c.id, c.name::text AS name FROM videos v "
             "JOIN video_categories c ON c.id = v.category_id WHERE v.id = ANY($1::bigint[])",
             TableHelpers::BigintArrayText(videoIds))) {
        details[std::stoll(row.at("video_id"))].category =
            NamedId{ std::stoll(row.at("id")), row.at("name") };
    }
    if (!viewerPersonId.has_value()) {
        return details;
    }
    for (const KeyValueTable& row : TableHelpers::VideoWatches(databaseHelper)
             .ListForVideos(transaction, *viewerPersonId, videoIds)) {
        VideoDetails& mine = details[std::stoll(row.at("video_id"))];
        mine.finished = !row.at("finished_at").empty();
        mine.positionMs = std::stoll(row.at("position_ms"));
    }
    for (int64_t id : TableHelpers::VideoSaves(databaseHelper)
             .SavedAmong(transaction, *viewerPersonId, videoIds)) {
        details[id].saved = true;
    }
    return details;
}

}  // namespace Video
