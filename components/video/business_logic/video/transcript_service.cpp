#include "business_logic/video/transcript_service.h"

#include <algorithm>
#include <utility>

#include "business_logic/video/text_rules.h"
#include "util/types.h"

namespace Video {

namespace {

constexpr size_t kMaxLanguageTagLength = 35;
constexpr size_t kMaxLanguageTagPartLength = 8;

LibraryChange Invalid(std::string field, std::string message) {
    LibraryChange change;
    change.outcome = LibraryChange::Outcome::Invalid;
    change.field = std::move(field);
    change.message = std::move(message);
    return change;
}

bool IsLetter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

}  // namespace

bool IsLanguageTag(std::string_view text) {
    if (text.size() > kMaxLanguageTagLength) {
        return false;
    }
    bool isFirst = true;
    while (true) {
        const size_t end = std::min(text.find('-'), text.size());
        const std::string_view part = text.substr(0, end);
        const bool isGood = std::all_of(part.begin(), part.end(), [&](char c) {
            return IsLetter(c) || (!isFirst && c >= '0' && c <= '9');
        });
        if (!isGood || part.empty() || part.size() > kMaxLanguageTagPartLength
            || (isFirst && part.size() < 2)) {
            return false;
        }
        if (end == text.size()) {
            return true;
        }
        text.remove_prefix(end + 1);
        isFirst = false;
    }
}

TranscriptService::TranscriptService(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

LibraryChange TranscriptService::Replace(
    Transaction& transaction, int64_t videoId, const Transcript& transcript) {
    // Locked, so that two saves of one video's transcript take turns instead of
    // leaving a mix of both.
    if (transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT id FROM videos WHERE id = $1::bigint FOR UPDATE",
            StringFromInt(videoId)).empty()) {
        LibraryChange change;
        change.outcome = LibraryChange::Outcome::NotFound;
        return change;
    }
    if (transcript.lines.size() > kMaxLines) {
        return Invalid("lines", "That's too many lines: 20,000 at most.");
    }
    if (!transcript.lines.empty() && !IsLanguageTag(transcript.language)) {
        return Invalid("language", "Say which language it's in, such as en or pt-BR.");
    }
    std::vector<TableHelpers::VideoTranscriptLine> lines;
    lines.reserve(transcript.lines.size());
    for (size_t i = 0; i < transcript.lines.size(); ++i) {
        const TableHelpers::VideoTranscriptLine& line = transcript.lines[i];
        const std::string field = "lines[" + std::to_string(i) + "].";
        if (line.startMs < 0) {
            return Invalid(field + "start_ms", "A line can't start before the video.");
        }
        if (line.endMs < line.startMs) {
            return Invalid(field + "end_ms", "A line can't end before it starts.");
        }
        std::string words = Trimmed(line.words);
        if (words.empty()) {
            return Invalid(field + "text", "Every line needs words.");
        }
        switch (CheckText(words, kMaxLineLength, LineBreaks::Allowed)) {
            case TextProblem::TooLong:
                return Invalid(field + "text", "A line is too long: 1,000 characters at most.");
            case TextProblem::BadCharacter:
                return Invalid(field + "text", "A line has a character that can't be saved.");
            case TextProblem::None:
                break;
        }
        lines.push_back({ line.startMs, line.endMs, std::move(words) });
    }
    TableHelpers::VideoTranscripts(databaseHelper_).ReplaceForVideo(
        transaction, videoId, transcript.language, lines);
    LibraryChange change;
    change.id = videoId;
    return change;
}

Transcript TranscriptService::Load(Transaction& transaction, int64_t videoId) const {
    Transcript transcript;
    for (const KeyValueTable& row :
         TableHelpers::VideoTranscripts(databaseHelper_).ListForVideo(transaction, videoId)) {
        transcript.language = row.at("language");
        transcript.lines.push_back(
            { std::stoll(row.at("start_ms")), std::stoll(row.at("end_ms")), row.at("words") });
    }
    return transcript;
}

}  // namespace Video
