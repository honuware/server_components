#include "business_logic/video/transcript_search.h"

#include <algorithm>
#include <utility>

#include "business_logic/video/text_rules.h"
#include "db_schema/video_transcripts.h"
#include "sql_util/table_helpers/video_search_totals.h"
#include "util/types.h"

namespace Video {

namespace {

// The words that hold something to look for, parted by white space or by a slash,
// as DbSchema::SearchableWords parts a line's. A character outside ASCII counts:
// it may be a letter of another alphabet.
std::vector<std::string> WordsOf(std::string_view text) {
    std::vector<std::string> words;
    std::string word;
    bool hasLetter = false;
    const auto finish = [&] {
        if (hasLetter) {
            words.push_back(word);
        }
        word.clear();
        hasLetter = false;
    };
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '/') {
            finish();
            continue;
        }
        word += c;
        hasLetter = hasLetter || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
    }
    finish();
    return words;
}

// The word as to_tsquery reads a beginning. Quoted, so that nothing in it is an
// operator; a quote and a backslash are doubled.
std::string BeginningOf(std::string_view word) {
    std::string quoted = "'";
    for (char c : word) {
        if (c == '\'' || c == '\\') {
            quoted += c;
        }
        quoted += c;
    }
    return quoted + "':*";
}

// The parts of a word that have an apostrophe between letters, "don't" of
// "(don't)", each as a regular expression that finds it where a word begins. The
// apostrophe may be straight or curly, in the line and in what was typed.
//
// Postgres splits a word at its apostrophe, so its own search would take "done,
// take" for "don't".
std::vector<std::string> ApostropheWordsOf(std::string_view word) {
    constexpr std::string_view kCurly = "\xE2\x80\x99";
    std::vector<std::string> patterns;
    std::string letters;         // only letters and digits: nothing to escape
    bool hasApostrophe = false;  // one with a letter on each side
    bool afterApostrophe = false;
    const auto finish = [&] {
        if (hasApostrophe) {
            patterns.push_back("(^|[^[:alnum:]])" + letters);
        }
        letters.clear();
        hasApostrophe = false;
        afterApostrophe = false;
    };
    for (size_t i = 0; i < word.size();) {
        const auto c = static_cast<unsigned char>(word[i]);
        const bool curly = word.substr(i, kCurly.size()) == kCurly;
        if (c == '\'' || curly) {
            if (afterApostrophe) {
                finish();
            }
            afterApostrophe = !letters.empty();
            i += curly ? kCurly.size() : 1;
            continue;
        }
        const size_t length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        // Outside ASCII, U+0080 to U+00BF and U+2000 to U+207F are punctuation: the
        // other quotes, dashes and dots.
        const bool punctuation = c == 0xC2 || word.substr(i, 2) == "\xE2\x80"
            || word.substr(i, 2) == "\xE2\x81";
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || (c >= 0x80 && !punctuation);
        if (!letter) {
            finish();
        } else {
            if (afterApostrophe) {
                letters += "['\xE2\x80\x99]";
                hasApostrophe = true;
                afterApostrophe = false;
            }
            letters += word.substr(i, length);
        }
        i += length;
    }
    finish();
    return patterns;
}

}  // namespace

TranscriptSearch::TranscriptSearch(DatabaseHelper databaseHelper, VideoLibrarySettings settings)
    : databaseHelper_(databaseHelper), settings_(std::move(settings)) {
    settings_.transcriptSearchMaxResults =
        std::clamp<int64_t>(settings_.transcriptSearchMaxResults, 1, 100);
    // The totals are indexed by their words, and an index entry has a largest size.
    settings_.transcriptSearchMaxLength =
        std::clamp<int64_t>(settings_.transcriptSearchMaxLength, 1, 500);
    settings_.searchTotalsKeepDays =
        std::clamp<int64_t>(settings_.searchTotalsKeepDays, 1, 3650);
}

TranscriptMatches TranscriptSearch::Find(
    Transaction& transaction, const TableHelpers::VideosFilter& viewer, std::string_view text) {
    TranscriptMatches found;
    const std::string typed = Trimmed(text);
    const auto maxLength = static_cast<size_t>(settings_.transcriptSearchMaxLength);
    // A tab or a line break came with something pasted, and parts words as a space does.
    switch (CheckText(typed, maxLength, LineBreaks::Allowed)) {
        case TextProblem::TooLong:
            found.problem = { "q", "Search for " + std::to_string(maxLength)
                + " characters at most." };
            return found;
        case TextProblem::BadCharacter:
            found.problem = { "q", "The search has a character that can't be looked for." };
            return found;
        case TextProblem::None:
            break;
    }
    const std::vector<std::string> words = WordsOf(typed);
    if (words.empty()) {
        found.problem = { "q", "Type a word to look for." };
        return found;
    }

    ExecParamsHelper params;
    std::string query;
    std::string asSaid;
    for (const std::string& word : words) {
        query += (query.empty() ? "(to_tsquery('simple'::regconfig, "
                                : " && (to_tsquery('simple'::regconfig, ")
            + params.AddParam(BeginningOf(word)) + ")";
        const std::vector<std::string> patterns = ApostropheWordsOf(word);
        for (const std::string& pattern : patterns) {
            asSaid += " AND l.words ~* " + params.AddParam(pattern);
        }
        // The stem of "we're" is "re", which "you're" has as well.
        if (patterns.empty()) {
            query += " || plainto_tsquery('english'::regconfig, " + params.AddParam(word) + ")";
        }
        query += ")";
    }
    const std::string access = TableHelpers::VideoViewerCondition(viewer, params);
    const std::string limit =
        params.AddParam(StringFromInt(settings_.transcriptSearchMaxResults));
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArrayHelper(
        "WITH found AS (SELECT v.id, v.title, v.description, v.owner_person_id, v.status, "
        "v.visibility, v.duration_ms, v.created_at, v.updated_at, v.category_id, v.added_at, "
        "l.language, l.start_ms, l.end_ms, l.words, "
        "row_number() OVER (PARTITION BY l.video_id ORDER BY l.start_ms, l.id) AS place "
        "FROM video_transcript_lines l JOIN videos v ON v.id = l.video_id WHERE "
            + DbSchema::SearchableWords("l.words") + " @@ (" + query + ")" + asSaid
            + " AND " + access + ") "
        "SELECT *, count(*) OVER () AS total FROM found "
        "ORDER BY place, COALESCE(added_at, created_at) DESC, id DESC LIMIT " + limit + "::bigint",
        params);
    if (rows.empty()) {
        ClearOldTotals(transaction);
        TableHelpers::VideoSearchTotals(databaseHelper_).AddSearch(
            transaction, typed, settings_.timeZone);
        return found;
    }
    found.total = std::stoll(rows[0].at("total"));
    for (const KeyValueTable& row : rows) {
        found.matches.push_back({ VideoFromKeyValueTable(row), row.at("language"),
            { std::stoll(row.at("start_ms")), std::stoll(row.at("end_ms")), row.at("words") } });
    }
    return found;
}

SearchTotals TranscriptSearch::FoundNothing(Transaction& transaction) {
    ClearOldTotals(transaction);
    SearchTotals totals;
    totals.keptDays = settings_.searchTotalsKeepDays;
    for (const KeyValueTable& row : TableHelpers::VideoSearchTotals(databaseHelper_)
             .ListMostSearched(transaction, kMaxTotals, &totals.total)) {
        totals.items.push_back(
            { row.at("words"), std::stoll(row.at("search_count")), row.at("last_day") });
    }
    return totals;
}

void TranscriptSearch::ClearOldTotals(Transaction& transaction) {
    TableHelpers::VideoSearchTotals(databaseHelper_).DeleteOlderThan(
        transaction, settings_.searchTotalsKeepDays, settings_.timeZone);
}

}  // namespace Video
