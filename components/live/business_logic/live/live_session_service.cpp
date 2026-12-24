#include "business_logic/live/live_session_service.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <utility>

#include "business_logic/video/access_rule.h"
#include "business_logic/video/text_rules.h"
#include "db_schema/live_sessions.h"
#include "db_schema/video_sources.h"
#include "db_schema/videos.h"
#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/live_signals.h"
#include "sql_util/table_helpers/videos.h"
#include "util/video_address.h"

namespace Live {

namespace {

using Outcome = LiveSessionResult::Outcome;

constexpr std::array kVisibilities = {
    DbSchema::kVideoVisibilityPrivate, DbSchema::kVideoVisibilityLink,
    DbSchema::kVideoVisibilitySignedIn, DbSchema::kVideoVisibilityPermission,
    DbSchema::kVideoVisibilityPublic };

// 1/1/2100: past it a time is a mistake in its units.
constexpr int64_t kLatestStartUs = 4102444800000000;

LiveSessionResult Failed(Outcome outcome, std::string message = {}, std::string field = {}) {
    LiveSessionResult result;
    result.outcome = outcome;
    result.message = std::move(message);
    result.field = std::move(field);
    return result;
}

LiveSessionResult Invalid(std::string field, std::string message) {
    return Failed(Outcome::Invalid, std::move(message), std::move(field));
}

LiveSessionResult SavedAs(int64_t id) {
    LiveSessionResult result;
    result.id = id;
    return result;
}

struct CheckedSession {
    KeyValueTable row;
    std::vector<int64_t> permissionIds;
};

// Fills `checked` when the outcome is Saved.
LiveSessionResult Check(
    Transaction& transaction, const LiveSessionInput& input, CheckedSession& checked) {
    const std::string title = Video::Trimmed(input.title);
    if (title.empty()) {
        return Invalid("title", "Give the session a title.");
    }
    if (Video::CheckText(title, LiveSessionService::kMaxTitleLength, Video::LineBreaks::Refused)
        != Video::TextProblem::None) {
        return Invalid("title", "Use up to 200 ordinary characters for the title.");
    }
    if (Video::CheckText(input.description, LiveSessionService::kMaxDescriptionLength,
            Video::LineBreaks::Allowed) != Video::TextProblem::None) {
        return Invalid("description", "Use up to 5000 ordinary characters for the description.");
    }
    if (!input.scheduledStartAtUs.has_value() || *input.scheduledStartAtUs <= 0
        || *input.scheduledStartAtUs > kLatestStartUs) {
        return Invalid("scheduled_start_at", "Say when the session starts.");
    }
    std::string broadcastId;
    if (!Video::Trimmed(input.sourceUrl).empty()) {
        broadcastId = BroadcastIdFromAddress(input.sourceUrl);
        if (broadcastId.empty()) {
            return Invalid("source_url", "Paste the broadcast's YouTube link.");
        }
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
        for (int64_t id : permissionIds) {
            if (transaction.RunSqlStatementReturningKeyValueTableArray(
                    "SELECT id FROM permissions WHERE id = $1::bigint", StringFromInt(id)).empty()) {
                return Invalid("permission_ids", "One of the permissions doesn't exist.");
            }
        }
    } else if (!permissionIds.empty()) {
        // Refused rather than ignored: whoever sent it thinks it limits the session.
        return Invalid("permission_ids", "Permissions go only with the permission visibility.");
    }
    checked.permissionIds.assign(permissionIds.begin(), permissionIds.end());
    checked.row = {
        { std::string(DbSchema::kLiveSessionsTitle), title },
        { std::string(DbSchema::kLiveSessionsDescription), input.description },
        { std::string(DbSchema::kLiveSessionsScheduledStartAt),
          StringFromInt(*input.scheduledStartAtUs) },
        { std::string(DbSchema::kLiveSessionsProvider),
          broadcastId.empty() ? std::string() : std::string(DbSchema::kVideoProviderYouTube) },
        { std::string(DbSchema::kLiveSessionsBroadcastId), broadcastId },
        { std::string(DbSchema::kLiveSessionsVisibility), input.visibility },
    };
    return {};
}

}  // namespace

std::string BroadcastIdFromAddress(std::string_view pasted) {
    std::string address(pasted);
    // youtube.com/live/<id> is what YouTube's Share button gives for a broadcast.
    // It's read as the /shorts/ address of the same shape, so that every check on
    // the host and the ID is still ParseVideoAddress's.
    constexpr std::string_view kLive = "/live/";
    const size_t at = address.find(kLive);
    if (at != std::string::npos) {
        address.replace(at, kLive.size(), "/shorts/");
    }
    const Util::VideoAddress parsed = Util::ParseVideoAddress(address);
    return parsed.kind == Util::VideoAddress::Kind::YouTube ? parsed.youtubeId : std::string();
}

LiveSessionService::LiveSessionService(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

bool LiveSessionService::CanMove(std::string_view from, std::string_view to) {
    if (from == DbSchema::kLiveStatusScheduled) {
        return to == DbSchema::kLiveStatusLive || to == DbSchema::kLiveStatusCancelled;
    }
    return from == DbSchema::kLiveStatusLive && to == DbSchema::kLiveStatusEnded;
}

bool LiveSessionService::CanView(
    const Video::VideoViewer& viewer, const LiveSessionRecord& session) {
    return Video::MayWatch(viewer, {
        /*ownerPersonId=*/std::nullopt,
        /*isPublished=*/true,
        session.visibility,
        session.permissionIds,
    });
}

LiveSessionResult LiveSessionService::Create(
    Transaction& transaction, const LiveSessionInput& input) {
    CheckedSession checked;
    const LiveSessionResult result = Check(transaction, input, checked);
    if (result.outcome != Outcome::Saved) {
        return result;
    }
    TableHelpers::LiveSessions table(databaseHelper_);
    const int64_t id = table.AddSession(transaction, checked.row);
    table.ReplacePermissions(transaction, id, checked.permissionIds);
    return SavedAs(id);
}

LiveSessionResult LiveSessionService::Update(
    Transaction& transaction, int64_t sessionId, const LiveSessionInput& input) {
    TableHelpers::LiveSessions table(databaseHelper_);
    if (table.LockSession(transaction, sessionId).empty()) {
        return Failed(Outcome::NotFound);
    }
    CheckedSession checked;
    const LiveSessionResult result = Check(transaction, input, checked);
    if (result.outcome != Outcome::Saved) {
        return result;
    }
    table.UpdateSession(transaction, sessionId, checked.row);
    table.ReplacePermissions(transaction, sessionId, checked.permissionIds);
    return SavedAs(sessionId);
}

LiveSessionResult LiveSessionService::Move(
    Transaction& transaction, int64_t sessionId, std::string_view to,
    std::string_view timeColumn, const std::string& refusal) {
    TableHelpers::LiveSessions table(databaseHelper_);
    const KeyValueTable row = table.LockSession(transaction, sessionId);
    if (row.empty()) {
        return Failed(Outcome::NotFound);
    }
    const std::string& from = row.at(std::string(DbSchema::kLiveSessionsStatus));
    if (from == to) {
        return SavedAs(sessionId);
    }
    if (!CanMove(from, to)) {
        return Failed(Outcome::Refused, refusal);
    }
    table.UpdateSession(transaction, sessionId, {
        { std::string(DbSchema::kLiveSessionsStatus), std::string(to) },
        { std::string(timeColumn), transaction.RunSqlStatementReturningOneValue("SELECT now_us()") },
    });
    if (to != DbSchema::kLiveStatusLive) {
        TableHelpers::LiveParticipants(databaseHelper_).CloseAll(transaction, sessionId);
        TableHelpers::LiveSignals(databaseHelper_).DeleteForSession(transaction, sessionId);
        TableHelpers::LiveGuestViewKeys(databaseHelper_).RevokeForSession(transaction, sessionId);
    }
    return SavedAs(sessionId);
}

LiveSessionResult LiveSessionService::Start(Transaction& transaction, int64_t sessionId) {
    return Move(transaction, sessionId, DbSchema::kLiveStatusLive,
        DbSchema::kLiveSessionsStartedAt, "This session is over. Schedule a new one.");
}

LiveSessionResult LiveSessionService::End(Transaction& transaction, int64_t sessionId) {
    return Move(transaction, sessionId, DbSchema::kLiveStatusEnded,
        DbSchema::kLiveSessionsEndedAt, "This session never started. Cancel it instead.");
}

LiveSessionResult LiveSessionService::Cancel(Transaction& transaction, int64_t sessionId) {
    return Move(transaction, sessionId, DbSchema::kLiveStatusCancelled,
        DbSchema::kLiveSessionsEndedAt, "This session has started already. End it instead.");
}

LiveSessionResult LiveSessionService::AttachRecording(
    Transaction& transaction, int64_t sessionId, std::optional<int64_t> videoId) {
    TableHelpers::LiveSessions table(databaseHelper_);
    const KeyValueTable row = table.LockSession(transaction, sessionId);
    if (row.empty()) {
        return Failed(Outcome::NotFound);
    }
    if (row.at(std::string(DbSchema::kLiveSessionsStatus)) != DbSchema::kLiveStatusEnded) {
        return Failed(Outcome::Refused, "End the session before you attach its recording.");
    }
    if (videoId.has_value()
        && TableHelpers::Videos(databaseHelper_).GetVideo(transaction, *videoId).empty()) {
        return Invalid("video_id", "There is no such video.");
    }
    table.UpdateSession(transaction, sessionId, {
        { std::string(DbSchema::kLiveSessionsVideoId),
          videoId.has_value() ? StringFromInt(*videoId) : std::string() },
    });
    return SavedAs(sessionId);
}

std::optional<LiveSessionRecord> LiveSessionService::Load(
    Transaction& transaction, int64_t sessionId) const {
    const TableHelpers::LiveSessions table(databaseHelper_);
    const KeyValueTable row = table.GetSession(transaction, sessionId);
    if (row.empty()) {
        return std::nullopt;
    }
    LiveSessionRecord session = LiveSessionFromKeyValueTable(row);
    session.permissionIds = table.PermissionIds(transaction, sessionId);
    return session;
}

std::vector<LiveSessionRecord> LiveSessionService::WithPermissions(
    Transaction& transaction, const KeyValueTableArray& rows) const {
    // One query, however many sessions there are.
    std::map<int64_t, std::vector<int64_t>> permissionIds;
    for (const KeyValueTable& row :
         TableHelpers::LiveSessions(databaseHelper_).ListPermissions(transaction)) {
        permissionIds[std::stoll(row.at("live_session_id"))].push_back(
            std::stoll(row.at("permission_id")));
    }
    std::vector<LiveSessionRecord> sessions;
    for (const KeyValueTable& row : rows) {
        sessions.push_back(LiveSessionFromKeyValueTable(row));
        sessions.back().permissionIds = permissionIds[sessions.back().id];
    }
    return sessions;
}

std::vector<LiveSessionRecord> LiveSessionService::ListFor(
    Transaction& transaction, const Video::VideoViewer& viewer) const {
    std::vector<LiveSessionRecord> sessions = WithPermissions(transaction,
        TableHelpers::LiveSessions(databaseHelper_).ListUpcomingAndLive(transaction));
    // Asked in C++ rather than SQL, so that there's one copy of the rule. A site has
    // a handful of sessions coming up.
    sessions.erase(
        std::remove_if(sessions.begin(), sessions.end(),
            [&](const LiveSessionRecord& session) { return !CanView(viewer, session); }),
        sessions.end());
    return sessions;
}

std::vector<LiveSessionRecord> LiveSessionService::ListAll(Transaction& transaction) const {
    return WithPermissions(
        transaction, TableHelpers::LiveSessions(databaseHelper_).ListAll(transaction));
}

}  // namespace Live
