#include "business_logic/video/video_library_query.h"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

#include "business_logic/video/text_rules.h"
#include "util/types.h"

namespace Video {

namespace {

using TableHelpers::BigintArrayText;

constexpr const char* kVideoColumns =
    "v.id, v.title, v.description, v.owner_person_id, v.status, v.visibility, "
    "v.duration_ms, v.created_at, v.updated_at, v.category_id, v.added_at";

// When a video went on the site. A row made ready without VideoService has no
// added_at, and goes by when it was made.
constexpr const char* kAddedAt = "COALESCE(v.added_at, v.created_at)";

LibraryProblem Problem(std::string field, std::string message) {
    return { std::move(field), std::move(message) };
}

bool IsGrouping(LevelKind kind) {
    return kind == LevelKind::Instructor || kind == LevelKind::Category || kind == LevelKind::Tag;
}

const char* KindName(LevelKind kind) {
    switch (kind) {
        case LevelKind::Instructor: return "instructor";
        case LevelKind::Category: return "category";
        case LevelKind::Tag: return "tag";
        case LevelKind::NewVideos: return "new";
        case LevelKind::NotWatched: return "unwatched";
        case LevelKind::Saved: return "saved";
    }
    return "";
}

std::vector<std::string_view> Split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        const size_t end = text.find(separator, start);
        parts.push_back(text.substr(start, end == std::string_view::npos ? end : end - start));
        if (end == std::string_view::npos) {
            return parts;
        }
        start = end + 1;
    }
}

// A whole number from 1 up, of at most 18 digits; nothing for anything else.
std::optional<int64_t> ParseId(std::string_view text) {
    if (text.empty() || text.size() > 18
        || text.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }
    const int64_t id = std::stoll(std::string(text));
    return id >= 1 ? std::optional<int64_t>(id) : std::nullopt;
}

// The pattern that finds `text` anywhere, with LIKE's own characters escaped.
std::string Escaped(std::string_view text) {
    std::string escaped;
    for (char c : text) {
        if (c == '\\' || c == '%' || c == '_') {
            escaped += '\\';
        }
        escaped += c;
    }
    return escaped;
}

std::vector<std::string> Words(std::string_view text) {
    std::vector<std::string> words;
    std::string word;
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!word.empty()) {
                words.push_back(std::move(word));
                word.clear();
            }
        } else {
            word += c;
        }
    }
    if (!word.empty()) {
        words.push_back(std::move(word));
    }
    return words;
}

// The IDs that count in each level: the opened group's alone where one is opened.
std::vector<std::vector<int64_t>> EffectiveIds(const LibraryRequest& request) {
    std::vector<std::vector<int64_t>> ids;
    size_t grouping = 0;
    for (const StackLevel& level : request.levels) {
        if (IsGrouping(level.kind) && grouping < request.open.size()) {
            ids.push_back({ request.open[grouping] });
        } else {
            ids.push_back(level.ids);
        }
        grouping += IsGrouping(level.kind) ? 1 : 0;
    }
    return ids;
}

std::vector<const StackLevel*> GroupingLevels(const LibraryRequest& request) {
    std::vector<const StackLevel*> levels;
    for (const StackLevel& level : request.levels) {
        if (IsGrouping(level.kind)) {
            levels.push_back(&level);
        }
    }
    return levels;
}

int64_t DaysInMonth(int64_t year, int64_t month) {
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        return leap ? 29 : 28;
    }
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
}

// The joins that reach a grouping kind's rows from `videos v`, the row's ID and
// its name.
struct GroupSource {
    const char* joins;
    const char* id;
    const char* name;
};

GroupSource SourceOf(LevelKind kind) {
    switch (kind) {
        case LevelKind::Instructor:
            return { " JOIN video_instructors gi ON gi.video_id = v.id"
                     " JOIN people gp ON gp.id = gi.person_id",
                     "gp.id", "btrim(gp.first_name || ' ' || gp.last_name)" };
        case LevelKind::Category:
            return { " JOIN video_categories gc ON gc.id = v.category_id",
                     "gc.id", "gc.name::text" };
        default:
            return { " JOIN video_tag_assignments ga ON ga.video_id = v.id"
                     " JOIN video_tags gt ON gt.id = ga.tag_id",
                     "gt.id", "gt.name::text" };
    }
}

}  // namespace

std::optional<LevelKind> GroupingKindFromName(std::string_view name) {
    for (LevelKind kind : { LevelKind::Instructor, LevelKind::Category, LevelKind::Tag }) {
        if (name == KindName(kind)) {
            return kind;
        }
    }
    return std::nullopt;
}

LibraryProblem ParseStack(std::string_view text, std::vector<StackLevel>& levels) {
    levels.clear();
    if (text.empty()) {
        return {};
    }
    for (std::string_view part : Split(text, ';')) {
        const size_t colon = part.find(':');
        const std::string_view name = part.substr(0, colon);
        StackLevel level;
        if (const std::optional<LevelKind> grouping = GroupingKindFromName(name)) {
            level.kind = *grouping;
        } else if (name == KindName(LevelKind::NewVideos)) {
            level.kind = LevelKind::NewVideos;
        } else if (name == KindName(LevelKind::NotWatched)) {
            level.kind = LevelKind::NotWatched;
        } else if (name == KindName(LevelKind::Saved)) {
            level.kind = LevelKind::Saved;
        } else {
            return Problem("stack",
                "A filter is instructor, category, tag, new, unwatched or saved, and \""
                    + std::string(name.substr(0, 20)) + "\" is none of them.");
        }
        if (colon != std::string_view::npos) {
            for (std::string_view idText : Split(part.substr(colon + 1), ',')) {
                const std::optional<int64_t> id = ParseId(idText);
                if (!id.has_value()) {
                    return Problem("stack",
                        "A choice is an ID, and \"" + std::string(idText.substr(0, 20))
                            + "\" isn't one.");
                }
                level.ids.push_back(*id);
            }
        }
        levels.push_back(std::move(level));
    }
    return {};
}

LibraryProblem ParseOpenGroups(std::string_view text, std::vector<int64_t>& open) {
    open.clear();
    if (text.empty()) {
        return {};
    }
    for (std::string_view idText : Split(text, ';')) {
        const std::optional<int64_t> id = ParseId(idText);
        if (!id.has_value()) {
            return Problem("open",
                "An opened group is an ID, and \"" + std::string(idText.substr(0, 20))
                    + "\" isn't one.");
        }
        open.push_back(*id);
    }
    return {};
}

VideoLibraryQuery::VideoLibraryQuery(
    DatabaseHelper databaseHelper, TableHelpers::VideosFilter viewer,
    VideoLibrarySettings settings)
    : databaseHelper_(databaseHelper), viewer_(std::move(viewer)), settings_(std::move(settings)) {}

LibraryProblem VideoLibraryQuery::Check(
    Transaction& transaction, const LibraryRequest& request) const {
    if (request.levels.size() > kMaxLevels) {
        return Problem("stack", "A stack has 6 filters at most.");
    }
    std::map<LevelKind, std::set<int64_t>> chosen;
    for (const StackLevel& level : request.levels) {
        if (!IsGrouping(level.kind)) {
            if (!level.ids.empty()) {
                return Problem("stack",
                    std::string("The ") + KindName(level.kind) + " filter takes no choices.");
            }
            continue;
        }
        if (level.ids.empty()) {
            return Problem("stack",
                std::string("Choose at least one ") + KindName(level.kind) + ".");
        }
        if (level.ids.size() > kMaxChoicesInLevel) {
            return Problem("stack", "A filter has 20 choices at most.");
        }
        for (int64_t id : level.ids) {
            if (id < 1) {
                return Problem("stack", "A choice is an ID.");
            }
            chosen[level.kind].insert(id);
        }
    }
    const std::vector<const StackLevel*> grouping = GroupingLevels(request);
    if (request.open.size() > grouping.size()) {
        return Problem("open", "More groups are opened than the stack has filters with groups.");
    }
    for (size_t i = 0; i < request.open.size(); ++i) {
        const std::vector<int64_t>& ids = grouping[i]->ids;
        if (std::find(ids.begin(), ids.end(), request.open[i]) == ids.end()) {
            return Problem("open",
                "The opened group " + StringFromInt(request.open[i])
                    + " isn't one of its filter's choices.");
        }
    }
    if (request.day.has_value() && !request.month.has_value()) {
        return Problem("day", "A day needs its month.");
    }
    if (request.month.has_value() && !request.year.has_value()) {
        return Problem("month", "A month needs its year.");
    }
    if (request.year.has_value() && (*request.year < 1970 || *request.year > 9999)) {
        return Problem("year", "There is no such year.");
    }
    if (request.month.has_value() && (*request.month < 1 || *request.month > 12)) {
        return Problem("month", "There is no such month.");
    }
    if (request.day.has_value()
        && (*request.day < 1 || *request.day > DaysInMonth(*request.year, *request.month))) {
        return Problem("day", "That month has no such day.");
    }
    switch (CheckText(request.search, kMaxTextLength, LineBreaks::Refused)) {
        case TextProblem::None:
            break;
        case TextProblem::TooLong:
            return Problem("search", "The search is too long: 100 characters at most.");
        case TextProblem::BadCharacter:
            return Problem("search", "The search has a character that can't be used.");
    }
    if (chosen.empty()) {
        return {};
    }

    // One query for every chosen ID: which of them are on a video this viewer
    // may be shown. The rest get one answer, whether they exist or not.
    ExecParamsHelper params;
    std::string sql;
    for (const auto& [kind, ids] : chosen) {
        const std::string array = params.AddParam(
            BigintArrayText({ ids.begin(), ids.end() })) + "::bigint[]";
        const std::string access = TableHelpers::VideoViewerCondition(viewer_, params);
        sql += sql.empty() ? "" : " UNION ";
        if (kind == LevelKind::Instructor) {
            sql += "SELECT 'instructor' AS kind, i.person_id AS id FROM video_instructors i "
                "JOIN videos v ON v.id = i.video_id WHERE i.person_id = ANY(" + array + ") AND "
                + access;
        } else if (kind == LevelKind::Category) {
            sql += "SELECT 'category' AS kind, v.category_id AS id FROM videos v "
                "WHERE v.category_id = ANY(" + array + ") AND " + access;
        } else {
            sql += "SELECT 'tag' AS kind, a.tag_id AS id FROM video_tag_assignments a "
                "JOIN videos v ON v.id = a.video_id WHERE a.tag_id = ANY(" + array + ") AND "
                + access;
        }
    }
    std::set<std::pair<std::string, int64_t>> found;
    for (const KeyValueTable& row :
         transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params)) {
        found.insert({ row.at("kind"), std::stoll(row.at("id")) });
    }
    for (const auto& [kind, ids] : chosen) {
        for (int64_t id : ids) {
            if (found.count({ KindName(kind), id }) == 0) {
                return Problem("stack",
                    std::string("There is no ") + KindName(kind) + " " + StringFromInt(id) + ".");
            }
        }
    }
    return {};
}

std::string VideoLibraryQuery::LocalAddedTime(ExecParamsHelper& params) const {
    return "(to_timestamp(" + std::string(kAddedAt) + " / 1000000.0) AT TIME ZONE "
        + params.AddParam(settings_.timeZone) + "::text)";
}

std::string VideoLibraryQuery::Narrowing(
    const LibraryRequest& request, ExecParamsHelper& params, bool withDate) const {
    std::string sql = TableHelpers::VideoViewerCondition(viewer_, params);
    const std::vector<std::vector<int64_t>> ids = EffectiveIds(request);
    for (size_t i = 0; i < request.levels.size(); ++i) {
        switch (request.levels[i].kind) {
            case LevelKind::Instructor:
                sql += " AND EXISTS (SELECT 1 FROM video_instructors ni WHERE ni.video_id = v.id "
                    "AND ni.person_id = ANY(" + params.AddParam(BigintArrayText(ids[i]))
                    + "::bigint[]))";
                break;
            case LevelKind::Category:
                sql += " AND v.category_id = ANY(" + params.AddParam(BigintArrayText(ids[i]))
                    + "::bigint[])";
                break;
            case LevelKind::Tag:
                sql += " AND EXISTS (SELECT 1 FROM video_tag_assignments na "
                    "WHERE na.video_id = v.id AND na.tag_id = ANY("
                    + params.AddParam(BigintArrayText(ids[i])) + "::bigint[]))";
                break;
            case LevelKind::NewVideos:
                sql += " AND " + std::string(kAddedAt) + " >= now_us() - "
                    + params.AddParam(StringFromInt(settings_.newVideoDays))
                    + "::bigint * 86400000000";
                break;
            case LevelKind::NotWatched:
                // Signed out, nobody is known to have finished anything.
                if (viewer_.viewerPersonId.has_value()) {
                    sql += " AND NOT EXISTS (SELECT 1 FROM video_watches nw "
                        "WHERE nw.video_id = v.id AND nw.finished_at IS NOT NULL "
                        "AND nw.person_id = "
                        + params.AddParam(StringFromInt(*viewer_.viewerPersonId)) + "::bigint)";
                }
                break;
            case LevelKind::Saved:
                // Signed out, nobody is known to have saved anything.
                if (viewer_.viewerPersonId.has_value()) {
                    sql += " AND EXISTS (SELECT 1 FROM video_saves ns "
                        "WHERE ns.video_id = v.id AND ns.person_id = "
                        + params.AddParam(StringFromInt(*viewer_.viewerPersonId)) + "::bigint)";
                }
                break;
        }
    }
    for (const std::string& word : Words(request.search)) {
        const std::string pattern = params.AddParam("%" + Escaped(word) + "%") + "::text";
        sql += " AND (v.title ILIKE " + pattern + " OR v.description ILIKE " + pattern
            + " OR EXISTS (SELECT 1 FROM video_categories sc WHERE sc.id = v.category_id "
              "AND sc.name::text ILIKE " + pattern + ")"
            + " OR EXISTS (SELECT 1 FROM video_tag_assignments sa "
              "JOIN video_tags st ON st.id = sa.tag_id WHERE sa.video_id = v.id "
              "AND st.name::text ILIKE " + pattern + ")"
            + " OR EXISTS (SELECT 1 FROM video_instructors si "
              "JOIN people sp ON sp.id = si.person_id WHERE si.video_id = v.id "
              "AND (sp.first_name || ' ' || sp.last_name) ILIKE " + pattern + "))";
    }
    if (withDate) {
        const std::pair<const char*, const std::optional<int64_t>*> parts[] = {
            { "YEAR", &request.year }, { "MONTH", &request.month }, { "DAY", &request.day } };
        for (const auto& [part, value] : parts) {
            if (value->has_value()) {
                sql += " AND EXTRACT(" + std::string(part) + " FROM " + LocalAddedTime(params)
                    + ")::bigint = " + params.AddParam(StringFromInt(**value)) + "::bigint";
            }
        }
    }
    return sql;
}

LibraryGroups VideoLibraryQuery::Groups(
    Transaction& transaction, const LibraryRequest& request) const {
    LibraryGroups answer;
    answer.problem = Check(transaction, request);
    if (!answer.problem.Ok()) {
        return answer;
    }
    const std::vector<const StackLevel*> grouping = GroupingLevels(request);
    ExecParamsHelper params;
    if (request.open.size() < grouping.size()) {
        const StackLevel& level = *grouping[request.open.size()];
        const GroupSource source = SourceOf(level.kind);
        answer.kind = KindName(level.kind);
        // The level's own choices are in the narrowing, so a video is counted
        // under each chosen group it belongs to and under no other.
        const std::string sql = "SELECT " + std::string(source.id) + " AS id, "
            + source.name + " AS name, count(*) AS video_count FROM videos v" + source.joins
            + " WHERE " + Narrowing(request, params, true) + " AND " + source.id + " = ANY("
            + params.AddParam(BigintArrayText(level.ids)) + "::bigint[]) GROUP BY 1, 2";
        std::map<int64_t, LibraryGroup> found;
        for (const KeyValueTable& row :
             transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params)) {
            const int64_t id = std::stoll(row.at("id"));
            found[id] = { id, row.at("name"), std::stoll(row.at("video_count")) };
        }
        for (int64_t id : level.ids) {
            const auto group = found.find(id);
            if (group != found.end()) {
                answer.groups.push_back(group->second);
                found.erase(group);
            }
        }
        return answer;
    }

    if (request.day.has_value()) {
        answer.problem = Problem("day", "A day has no groups under it.");
        return answer;
    }
    const char* part = !request.year.has_value() ? "YEAR"
        : !request.month.has_value() ? "MONTH" : "DAY";
    answer.kind = !request.year.has_value() ? "year"
        : !request.month.has_value() ? "month" : "day";
    const std::string sql = "SELECT EXTRACT(" + std::string(part) + " FROM "
        + LocalAddedTime(params) + ")::bigint AS id, count(*) AS video_count FROM videos v WHERE "
        + Narrowing(request, params, true) + " GROUP BY 1 ORDER BY 1 DESC";
    for (const KeyValueTable& row :
         transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params)) {
        answer.groups.push_back(
            { std::stoll(row.at("id")), row.at("id"), std::stoll(row.at("video_count")) });
    }
    return answer;
}

LibraryPage VideoLibraryQuery::Videos(
    Transaction& transaction, const LibraryRequest& request,
    int64_t page, int64_t pageSize) const {
    if (page < 1 || pageSize < 1) {
        throw std::invalid_argument("VideoLibraryQuery::Videos - page and pageSize start at 1");
    }
    LibraryPage answer;
    answer.problem = Check(transaction, request);
    if (!answer.problem.Ok()) {
        return answer;
    }
    ExecParamsHelper countParams;
    answer.total = std::stoll(transaction.RunSqlStatementReturningOneValueHelper(
        "SELECT count(*) FROM videos v WHERE " + Narrowing(request, countParams, true),
        countParams));

    ExecParamsHelper params;
    // The place under the last Tag level whose tag (or tags) keep an order.
    std::string place;
    const std::vector<std::vector<int64_t>> ids = EffectiveIds(request);
    for (size_t i = request.levels.size(); i-- > 0;) {
        if (request.levels[i].kind != LevelKind::Tag) {
            continue;
        }
        const std::string tags = params.AddParam(BigintArrayText(ids[i])) + "::bigint[]";
        place += " WHEN EXISTS (SELECT 1 FROM video_tag_assignments oa WHERE oa.tag_id = ANY("
            + tags + ") AND oa.position IS NOT NULL) THEN (SELECT min(ob.position) "
            "FROM video_tag_assignments ob WHERE ob.video_id = v.id AND ob.tag_id = ANY("
            + tags + "))";
    }
    std::string sql = "SELECT " + std::string(kVideoColumns) + " FROM videos v WHERE "
        + Narrowing(request, params, true) + " ORDER BY "
        + (place.empty() ? std::string() : "CASE" + place + " END NULLS LAST, ")
        + kAddedAt + " DESC, v.id DESC";
    sql += " LIMIT " + params.AddParam(StringFromInt(pageSize)) + "::bigint";
    sql += " OFFSET (" + params.AddParam(StringFromInt(page)) + "::bigint - 1) * "
        + params.AddParam(StringFromInt(pageSize)) + "::bigint";
    for (const KeyValueTable& row :
         transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params)) {
        answer.videos.push_back(VideoFromKeyValueTable(row));
    }
    return answer;
}

LibrarySuggestions VideoLibraryQuery::Suggestions(
    Transaction& transaction, const LibraryRequest& request, LevelKind kind,
    std::string_view typedText, int64_t limit) const {
    LibrarySuggestions answer;
    if (!IsGrouping(kind)) {
        answer.problem = Problem("kind", "Suggestions are for instructor, category or tag.");
        return answer;
    }
    const std::string typed = Trimmed(typedText);
    switch (CheckText(typed, kMaxTextLength, LineBreaks::Refused)) {
        case TextProblem::None:
            break;
        case TextProblem::TooLong:
            answer.problem = Problem("text", "The text is too long: 100 characters at most.");
            return answer;
        case TextProblem::BadCharacter:
            answer.problem = Problem("text", "The text has a character that can't be used.");
            return answer;
    }
    answer.problem = Check(transaction, request);
    if (!answer.problem.Ok()) {
        return answer;
    }
    std::vector<int64_t> alreadyChosen;
    for (const StackLevel& level : request.levels) {
        if (level.kind == kind) {
            alreadyChosen.insert(alreadyChosen.end(), level.ids.begin(), level.ids.end());
        }
    }
    const GroupSource source = SourceOf(kind);
    ExecParamsHelper params;
    const std::string narrowing = Narrowing(request, params, true);
    const std::string chosen = params.AddParam(BigintArrayText(alreadyChosen)) + "::bigint[]";
    const std::string anywhere = params.AddParam("%" + Escaped(typed) + "%") + "::text";
    const std::string atStart = params.AddParam(Escaped(typed) + "%") + "::text";
    const std::string atWordStart = params.AddParam("% " + Escaped(typed) + "%") + "::text";
    const std::string most = params.AddParam(
        StringFromInt(std::clamp<int64_t>(limit, 1, kMaxSuggestions))) + "::bigint";
    const std::string sql =
        "WITH choices AS (SELECT " + std::string(source.id) + " AS id, " + source.name
        + " AS name, count(*) AS uses FROM videos v" + source.joins + " WHERE " + narrowing
        + " AND NOT (" + source.id + " = ANY(" + chosen + ")) GROUP BY 1, 2) "
        "SELECT t.total, c.id, c.name, c.uses FROM (SELECT count(*) AS total FROM choices) t "
        "LEFT JOIN (SELECT id, name, uses, row_number() OVER (ORDER BY "
        "(name ILIKE " + atStart + " OR name ILIKE " + atWordStart + ") DESC, uses DESC, "
        "name, id) AS place FROM choices WHERE name ILIKE " + anywhere + ") c "
        "ON c.place <= " + most + " ORDER BY c.place";
    for (const KeyValueTable& row :
         transaction.RunSqlStatementReturningKeyValueTableArrayHelper(sql, params)) {
        answer.total = std::stoll(row.at("total"));
        if (!row.at("id").empty()) {
            answer.items.push_back(
                { std::stoll(row.at("id")), row.at("name"), std::stoll(row.at("uses")) });
        }
    }
    return answer;
}

}  // namespace Video
