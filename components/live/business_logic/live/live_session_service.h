#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/live/live_records.h"
#include "business_logic/video/video_access_policy.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Live {

// A session as the managing page sends it, whole. An update replaces everything
// here, so a field left out is cleared.
struct LiveSessionInput {
    std::string title;
    std::string description;
    std::optional<int64_t> scheduledStartAtUs;
    std::string sourceUrl;  // the broadcast's YouTube address as pasted, or ""
    std::string visibility;
    std::vector<int64_t> permissionIds;
};

struct LiveSessionResult {
    // Refused: fine in itself, and not possible with the session as it is.
    enum class Outcome { Saved, NotFound, Refused, Invalid };

    Outcome outcome = Outcome::Saved;
    int64_t id = 0;
    // What to tell the person, for Refused and Invalid, and for Invalid the field at
    // fault.
    std::string field;
    std::string message;
};

// Schedules, starts, ends and shows live sessions. Who may manage them is the
// routes' question.
class LiveSessionService {
public:
    // In characters.
    static constexpr size_t kMaxTitleLength = 200;
    static constexpr size_t kMaxDescriptionLength = 5000;

    explicit LiveSessionService(DatabaseHelper databaseHelper);

    // Whether a session's status may move: scheduled to live or cancelled, and live
    // to ended. Never back.
    static bool CanMove(std::string_view from, std::string_view to);

    // Who may watch a session, by the rule for videos (Video::MayWatch). A session
    // has no owner and is never a draft, so only its visibility counts. `link` opens
    // to nobody but the people who manage videos: a session has no share links.
    static bool CanView(const Video::VideoViewer& viewer, const LiveSessionRecord& session);

    LiveSessionResult Create(Transaction& transaction, const LiveSessionInput& input);
    // Never touches the status or the recording.
    LiveSessionResult Update(
        Transaction& transaction, int64_t sessionId, const LiveSessionInput& input);

    // Starting a session that is live and ending one that has ended change nothing
    // and are no error: a click sent twice, or a page and an app both ending it.
    LiveSessionResult Start(Transaction& transaction, int64_t sessionId);
    // Ending or cancelling also takes every guest off, deletes their messages and
    // stops the guest-view keys.
    LiveSessionResult End(Transaction& transaction, int64_t sessionId);
    LiveSessionResult Cancel(Transaction& transaction, int64_t sessionId);
    // Says which video is the recording, or none. Only once the session has ended.
    LiveSessionResult AttachRecording(
        Transaction& transaction, int64_t sessionId, std::optional<int64_t> videoId);

    // The session with its permission IDs, or empty.
    std::optional<LiveSessionRecord> Load(Transaction& transaction, int64_t sessionId) const;
    // The upcoming and live ones this viewer may watch, soonest first.
    std::vector<LiveSessionRecord> ListFor(
        Transaction& transaction, const Video::VideoViewer& viewer) const;
    // Every session, latest start first.
    std::vector<LiveSessionRecord> ListAll(Transaction& transaction) const;

private:
    LiveSessionResult Move(
        Transaction& transaction, int64_t sessionId, std::string_view to,
        std::string_view timeColumn, const std::string& refusal);
    std::vector<LiveSessionRecord> WithPermissions(
        Transaction& transaction, const KeyValueTableArray& rows) const;

    DatabaseHelper databaseHelper_;
};

// The YouTube ID in a pasted address of a broadcast, or "" when it isn't one. Takes
// what Util::ParseVideoAddress does and YouTube's own youtube.com/live/ addresses.
std::string BroadcastIdFromAddress(std::string_view pasted);

}  // namespace Live
