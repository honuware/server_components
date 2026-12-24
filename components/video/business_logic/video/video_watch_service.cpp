#include "business_logic/video/video_watch_service.h"

#include <algorithm>
#include <utility>

#include "business_logic/video/text_rules.h"
#include "sql_util/table_helpers/video_saves.h"
#include "sql_util/table_helpers/video_watches.h"
#include "util/types.h"

namespace Video {

namespace {

constexpr const char* kVideoColumns =
    "v.id, v.title, v.description, v.owner_person_id, v.status, v.visibility, "
    "v.duration_ms, v.created_at, v.updated_at, v.category_id, v.added_at";

LibraryChange Change(
    LibraryChange::Outcome outcome, std::string field = {}, std::string message = {}) {
    LibraryChange change;
    change.outcome = outcome;
    change.field = std::move(field);
    change.message = std::move(message);
    return change;
}

}  // namespace

VideoWatchService::VideoWatchService(
    DatabaseHelper databaseHelper, TableHelpers::VideosFilter viewer)
    : databaseHelper_(databaseHelper), viewer_(std::move(viewer)) {}

bool VideoWatchService::MayWatch(Transaction& transaction, int64_t videoId) const {
    ExecParamsHelper params;
    const std::string id = params.AddParam(StringFromInt(videoId));
    return !transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
        "SELECT v.id FROM videos v WHERE v.id = " + id + "::bigint AND "
            + TableHelpers::VideoViewerCondition(viewer_, params),
        params).empty();
}

bool VideoWatchService::SaveProgress(
    Transaction& transaction, int64_t videoId, int64_t positionMs,
    std::optional<int64_t> reportedDurationMs) {
    if (!viewer_.viewerPersonId.has_value()) {
        return false;
    }
    ExecParamsHelper params;
    const std::string id = params.AddParam(StringFromInt(videoId));
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
        "SELECT v.duration_ms FROM videos v WHERE v.id = " + id + "::bigint AND "
            + TableHelpers::VideoViewerCondition(viewer_, params),
        params);
    if (rows.empty()) {
        return false;
    }
    const std::string& stored = rows[0].at("duration_ms");
    const int64_t durationMs = !stored.empty() ? std::stoll(stored) : reportedDurationMs.value_or(0);
    const int64_t position = std::max<int64_t>(positionMs, 0);
    // In floating point, so no length overflows.
    const bool finishes = durationMs > 0
        && static_cast<double>(position) * 100.0
            >= static_cast<double>(durationMs) * static_cast<double>(kFinishedPercent);
    TableHelpers::VideoWatches(databaseHelper_)
        .SaveProgress(transaction, *viewer_.viewerPersonId, videoId, position, finishes);
    return true;
}

bool VideoWatchService::MarkWatched(Transaction& transaction, int64_t videoId, bool watched) {
    if (!viewer_.viewerPersonId.has_value() || !MayWatch(transaction, videoId)) {
        return false;
    }
    TableHelpers::VideoWatches(databaseHelper_)
        .SetFinished(transaction, *viewer_.viewerPersonId, videoId, watched);
    return true;
}

std::vector<VideoRecord> VideoWatchService::Listed(
    Transaction& transaction, const std::string& join, const std::string& order,
    int64_t limit) const {
    std::vector<VideoRecord> videos;
    if (!viewer_.viewerPersonId.has_value()) {
        return videos;
    }
    ExecParamsHelper params;
    const std::string person = params.AddParam(StringFromInt(*viewer_.viewerPersonId));
    const std::string access = TableHelpers::VideoViewerCondition(viewer_, params);
    const std::string most =
        params.AddParam(StringFromInt(std::clamp<int64_t>(limit, 1, kMaxListed)));
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
             "SELECT " + std::string(kVideoColumns) + " FROM videos v " + join
                 + " AND mine.person_id = " + person + "::bigint WHERE " + access
                 + " ORDER BY " + order + " LIMIT " + most + "::bigint",
             params)) {
        videos.push_back(VideoFromKeyValueTable(row));
    }
    return videos;
}

std::vector<VideoRecord> VideoWatchService::ContinueWatching(
    Transaction& transaction, int64_t limit) const {
    return Listed(transaction,
        "JOIN video_watches mine ON mine.video_id = v.id AND mine.finished_at IS NULL "
        "AND mine.position_ms > 0",
        "mine.last_watched_at DESC, v.id DESC", limit);
}

bool VideoWatchService::Save(Transaction& transaction, int64_t videoId) {
    if (!viewer_.viewerPersonId.has_value() || !MayWatch(transaction, videoId)) {
        return false;
    }
    TableHelpers::VideoSaves(databaseHelper_).Save(transaction, *viewer_.viewerPersonId, videoId);
    return true;
}

bool VideoWatchService::Unsave(Transaction& transaction, int64_t videoId) {
    if (!viewer_.viewerPersonId.has_value()) {
        return false;
    }
    TableHelpers::VideoSaves(databaseHelper_).Unsave(transaction, *viewer_.viewerPersonId, videoId);
    return true;
}

std::vector<VideoRecord> VideoWatchService::Saved(Transaction& transaction, int64_t limit) const {
    return Listed(transaction,
        "JOIN video_saves mine ON mine.video_id = v.id", "mine.created_at DESC, mine.id DESC", limit);
}

LibraryChange VideoWatchService::SaveView(
    Transaction& transaction, std::optional<int64_t> viewId,
    std::string_view given, std::string_view stack) {
    using Outcome = LibraryChange::Outcome;
    if (!viewer_.viewerPersonId.has_value()) {
        return Change(Outcome::NotFound);
    }
    const int64_t person = *viewer_.viewerPersonId;
    TableHelpers::VideoSavedViews views(databaseHelper_);
    const std::string name = Trimmed(given);
    if (name.empty()) {
        return Change(Outcome::Invalid, "name", "Give the view a name.");
    }
    switch (CheckText(name, kMaxViewNameLength, LineBreaks::Refused)) {
        case TextProblem::None:
            break;
        case TextProblem::TooLong:
            return Change(Outcome::Invalid, "name", "The name is too long: 60 characters at most.");
        case TextProblem::BadCharacter:
            return Change(Outcome::Invalid, "name", "The name has a character that can't be saved.");
    }
    const int64_t sameName = views.FindByName(transaction, person, name);
    if (sameName != 0 && sameName != viewId.value_or(0)) {
        return Change(Outcome::Invalid, "name", "You already have a view with that name.");
    }
    LibraryChange change;
    if (viewId.has_value()) {
        if (!views.UpdateView(transaction, person, *viewId, name, stack)) {
            return Change(Outcome::NotFound);
        }
        change.id = *viewId;
        return change;
    }
    if (views.ListForPerson(transaction, person).size() >= kMaxViewsPerPerson) {
        return Change(Outcome::Conflict, "name",
            "You have 30 saved views, which is the most. Delete one first.");
    }
    change.id = views.AddView(transaction, person, name, stack);
    return change;
}

LibraryChange VideoWatchService::DeleteView(Transaction& transaction, int64_t viewId) {
    if (!viewer_.viewerPersonId.has_value()
        || !TableHelpers::VideoSavedViews(databaseHelper_)
                .DeleteView(transaction, *viewer_.viewerPersonId, viewId)) {
        return Change(LibraryChange::Outcome::NotFound);
    }
    LibraryChange change;
    change.id = viewId;
    return change;
}

KeyValueTableArray VideoWatchService::Views(Transaction& transaction) const {
    if (!viewer_.viewerPersonId.has_value()) {
        return {};
    }
    return TableHelpers::VideoSavedViews(databaseHelper_)
        .ListForPerson(transaction, *viewer_.viewerPersonId);
}

std::optional<std::vector<NextVideo>> VideoWatchService::Next(
    Transaction& transaction, int64_t videoId, std::optional<int64_t> tagId) const {
    if (!MayWatch(transaction, videoId)) {
        return std::nullopt;
    }
    ExecParamsHelper params;
    const std::string access = TableHelpers::VideoViewerCondition(viewer_, params);
    std::string sql =
        "SELECT t.id AS tag_id, t.name::text AS tag_name, n.* FROM video_tag_assignments a "
        "JOIN video_tags t ON t.id = a.tag_id LEFT JOIN LATERAL (SELECT "
        + std::string(kVideoColumns) + " FROM video_tag_assignments b "
        "JOIN videos v ON v.id = b.video_id WHERE b.tag_id = a.tag_id "
        "AND b.position > a.position AND " + access + " ORDER BY b.position, v.id LIMIT 1) n ON TRUE "
        "WHERE a.position IS NOT NULL AND a.video_id = "
        + params.AddParam(StringFromInt(videoId)) + "::bigint";
    if (tagId.has_value()) {
        sql += " AND a.tag_id = " + params.AddParam(StringFromInt(*tagId)) + "::bigint";
    }
    sql += " ORDER BY t.name, t.id";
    std::vector<NextVideo> next;
    for (const KeyValueTable& row :
         transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params)) {
        NextVideo item;
        item.tagId = std::stoll(row.at("tag_id"));
        item.tagName = row.at("tag_name");
        if (!row.at("id").empty()) {
            item.video = VideoFromKeyValueTable(row);
        }
        next.push_back(std::move(item));
    }
    return next;
}

}  // namespace Video
