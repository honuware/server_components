#include "business_logic/video/chapter_service.h"

#include <set>
#include <utility>

#include "business_logic/video/text_rules.h"
#include "db_schema/video_chapters.h"
#include "sql_util/table_helpers/video_chapters.h"
#include "util/types.h"

namespace Video {

namespace {

ChapterResult Failed(ChapterResult::Outcome outcome) {
    ChapterResult result;
    result.outcome = outcome;
    return result;
}

ChapterResult Invalid(std::string field, std::string message) {
    ChapterResult result = Failed(ChapterResult::Outcome::Invalid);
    result.field = std::move(field);
    result.message = std::move(message);
    return result;
}

ChapterResult SavedAs(int64_t id) {
    ChapterResult result;
    result.id = id;
    return result;
}

}  // namespace

ChapterService::ChapterService(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

ChapterResult ChapterService::Replace(
    Transaction& transaction, int64_t videoId, const std::vector<Chapter>& chapters) {
    // Locked, so that two saves of one video's chapters take turns instead of
    // leaving a mix of both.
    const KeyValueTableArray video = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT duration_ms FROM videos WHERE id = $1::bigint FOR UPDATE", StringFromInt(videoId));
    if (video.empty()) {
        return Failed(ChapterResult::Outcome::NotFound);
    }
    if (chapters.size() > kMaxChapters) {
        return Invalid("chapters", "That's too many chapters: 500 at most.");
    }
    const std::string& duration = video[0].at("duration_ms");
    std::set<int64_t> kindIds;
    std::vector<KeyValueTable> rows;
    int64_t previousStart = -1;
    for (size_t i = 0; i < chapters.size(); ++i) {
        const Chapter& chapter = chapters[i];
        const std::string field = "chapters[" + std::to_string(i) + "].";
        if (chapter.startMs < 0) {
            return Invalid(field + "start_ms", "A chapter can't start before the video.");
        }
        if (chapter.startMs <= previousStart) {
            return Invalid(field + "start_ms",
                "Each chapter must start later than the one before it.");
        }
        if (!duration.empty() && chapter.startMs >= std::stoll(duration)) {
            return Invalid(field + "start_ms", "A chapter can't start after the video ends.");
        }
        previousStart = chapter.startMs;
        const std::string title = Trimmed(chapter.title);
        if (title.empty()) {
            return Invalid(field + "title", "Give every chapter a title.");
        }
        switch (CheckText(title, kMaxTitleLength, LineBreaks::Refused)) {
            case TextProblem::TooLong:
                return Invalid(field + "title", "A chapter's title is too long: 200 characters at most.");
            case TextProblem::BadCharacter:
                return Invalid(field + "title", "A chapter's title has a character that can't be saved.");
            case TextProblem::None:
                break;
        }
        KeyValueTable row = {
            { std::string(DbSchema::kVideoChaptersVideoId), StringFromInt(videoId) },
            { std::string(DbSchema::kVideoChaptersStartMs), StringFromInt(chapter.startMs) },
            { std::string(DbSchema::kVideoChaptersTitle), title },
        };
        if (chapter.kindId.has_value()) {
            kindIds.insert(*chapter.kindId);
            row[std::string(DbSchema::kVideoChaptersKindId)] = StringFromInt(*chapter.kindId);
        }
        rows.push_back(std::move(row));
    }
    TableHelpers::ChapterKinds kinds(databaseHelper_);
    // In ID order, so two saves can't wait on each other's kinds.
    for (int64_t kindId : kindIds) {
        if (!kinds.KeepKind(transaction, kindId)) {
            return Invalid("chapters", "One of the chapter kinds doesn't exist.");
        }
    }
    TableHelpers::VideoChapters table(databaseHelper_);
    table.DeleteForVideo(transaction, videoId);
    for (const KeyValueTable& row : rows) {
        table.AddChapter(transaction, row);
    }
    return SavedAs(videoId);
}

std::vector<Chapter> ChapterService::List(Transaction& transaction, int64_t videoId) const {
    std::vector<Chapter> chapters;
    for (const KeyValueTable& row :
         TableHelpers::VideoChapters(databaseHelper_).ListForVideo(transaction, videoId)) {
        Chapter chapter;
        chapter.startMs = std::stoll(row.at(std::string(DbSchema::kVideoChaptersStartMs)));
        chapter.title = row.at(std::string(DbSchema::kVideoChaptersTitle));
        const std::string& kindId = row.at(std::string(DbSchema::kVideoChaptersKindId));
        if (!kindId.empty()) {
            chapter.kindId = std::stoll(kindId);
        }
        chapter.kindName = row.at("kind_name");
        chapter.kindIcon = row.at("kind_icon");
        chapters.push_back(std::move(chapter));
    }
    return chapters;
}

std::vector<ChapterKind> ChapterService::ListKinds(Transaction& transaction) const {
    std::vector<ChapterKind> kinds;
    for (const KeyValueTable& row : TableHelpers::ChapterKinds(databaseHelper_).ListAll(transaction)) {
        ChapterKind kind;
        kind.id = std::stoll(row.at(std::string(DbSchema::kChapterKindsId)));
        kind.name = row.at(std::string(DbSchema::kChapterKindsName));
        kind.icon = row.at(std::string(DbSchema::kChapterKindsIcon));
        kind.sortOrder = std::stoll(row.at(std::string(DbSchema::kChapterKindsSortOrder)));
        kinds.push_back(std::move(kind));
    }
    return kinds;
}

ChapterResult ChapterService::SaveKind(Transaction& transaction, const ChapterKind& kind) {
    TableHelpers::ChapterKinds table(databaseHelper_);
    // So that the check for a name already taken still holds at the write.
    table.LockForWriting(transaction);
    if (kind.id != 0 && table.GetKind(transaction, kind.id).empty()) {
        return Failed(ChapterResult::Outcome::NotFound);
    }
    const std::string name = Trimmed(kind.name);
    if (name.empty()) {
        return Invalid("name", "Give the chapter kind a name.");
    }
    if (CheckText(name, kMaxKindNameLength, LineBreaks::Refused) != TextProblem::None) {
        return Invalid("name", "Use up to 50 ordinary characters for the name.");
    }
    if (CheckText(kind.icon, kMaxKindNameLength, LineBreaks::Refused) != TextProblem::None) {
        return Invalid("icon", "Use up to 50 ordinary characters for the icon's name.");
    }
    if (!transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT id FROM chapter_kinds WHERE name = $1::citext AND id <> $2::bigint",
            name, StringFromInt(kind.id)).empty()) {
        return Invalid("name", "There is a chapter kind with that name already.");
    }
    const KeyValueTable row = {
        { std::string(DbSchema::kChapterKindsName), name },
        { std::string(DbSchema::kChapterKindsIcon), kind.icon },
        { std::string(DbSchema::kChapterKindsSortOrder), StringFromInt(kind.sortOrder) },
    };
    if (kind.id == 0) {
        return SavedAs(table.AddKind(transaction, row));
    }
    table.UpdateKind(transaction, kind.id, row);
    return SavedAs(kind.id);
}

ChapterResult ChapterService::DeleteKind(Transaction& transaction, int64_t kindId) {
    TableHelpers::ChapterKinds table(databaseHelper_);
    // The table before the row, as SaveKind does, so that the two take turns. The
    // other way round, each could hold what the other needs next.
    table.LockForWriting(transaction);
    if (!table.LockKind(transaction, kindId)) {
        return Failed(ChapterResult::Outcome::NotFound);
    }
    if (TableHelpers::VideoChapters(databaseHelper_).CountOfKind(transaction, kindId) > 0) {
        return Failed(ChapterResult::Outcome::InUse);
    }
    table.DeleteKind(transaction, kindId);
    return SavedAs(kindId);
}

}  // namespace Video
