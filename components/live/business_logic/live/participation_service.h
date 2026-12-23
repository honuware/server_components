#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/live/live_records.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Live {

// What somebody agreed to when they asked to join.
struct ConsentInput {
    bool agreesToRecording = false;
    bool agreesToBeingShown = false;
    bool confirmsAdult = false;
    // LiveSettings::ConsentVersion of the wording they were shown.
    std::string version;
};

struct ParticipationResult {
    // Refused: fine in itself, and not possible as things stand.
    enum class Outcome { Done, NotFound, Refused, Invalid };

    Outcome outcome = Outcome::Done;
    // For Done: the row as it is now.
    ParticipantRecord participant;
    // For Refused and Invalid, what to tell the person, and for Invalid the field.
    std::string field;
    std::string message;
};

// Who joins a live session on camera, from asking to leaving. Everything here takes
// the session's lock first, so its moves happen one at a time and the limit on the
// stage holds however many hosts are clicking.
class ParticipationService {
public:
    ParticipationService(DatabaseHelper databaseHelper, Secrets::SecretsHelperPtr secrets);

    // The allowed moves:
    //   requested -> invited, declined, left
    //   invited   -> on_stage, declined, left, removed
    //   on_stage  -> left, removed
    // and nothing from declined, left or removed: asking again makes a new row.
    static bool CanMove(std::string_view from, std::string_view to);

    // For a viewer who may watch the session, which the caller checks. Refused
    // without consent (Invalid, naming the box left unticked), when the person has
    // an open request, after the host removed them from this session, and once the
    // session is over.
    ParticipationResult Request(
        Transaction& transaction, int64_t sessionId, int64_t personId, const ConsentInput& consent);
    // The invited guest comes on stage.
    ParticipationResult Enter(Transaction& transaction, int64_t sessionId, int64_t personId);
    // The person takes back their request, turns the invitation down or leaves the
    // stage. When it's over already nothing changes, and `participant` says how it
    // ended. These three only ever touch the person's own row.
    ParticipationResult Leave(Transaction& transaction, int64_t sessionId, int64_t personId);

    // For the host. Refused when the stage is full or the move isn't allowed.
    ParticipationResult Invite(Transaction& transaction, int64_t participantId);
    ParticipationResult Decline(Transaction& transaction, int64_t participantId);
    // Back to watching, no hard feelings: they may ask again.
    ParticipationResult SendBack(Transaction& transaction, int64_t participantId);
    // Off, and not back on in this session.
    ParticipationResult Remove(Transaction& transaction, int64_t participantId);

    // The person's own newest row in the session, or empty.
    std::optional<ParticipantRecord> Find(
        Transaction& transaction, int64_t sessionId, int64_t personId) const;
    // Everyone who has asked, in the order they did: for the host.
    std::vector<ParticipantRecord> List(Transaction& transaction, int64_t sessionId) const;
    // The names of the others on stage, for a guest who is on stage too; empty for
    // anyone else.
    std::vector<std::string> OthersOnStage(
        Transaction& transaction, const ParticipantRecord& guest) const;

private:
    // Moves a row whose session is locked, and ends its connection when that's what
    // the move means.
    ParticipationResult Move(
        Transaction& transaction, const ParticipantRecord& participant, std::string_view to);
    ParticipationResult MoveById(
        Transaction& transaction, int64_t participantId, std::string_view to);

    DatabaseHelper databaseHelper_;
    Secrets::SecretsHelperPtr secrets_;
};

}  // namespace Live
