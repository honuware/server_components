#include "business_logic/live/participation_service.h"

#include <utility>

#include "business_logic/live/live_settings.h"
#include "db_schema/live_participants.h"
#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/live_signals.h"
#include "util/types.h"

namespace Live {

namespace {

using namespace DbSchema;
using Outcome = ParticipationResult::Outcome;

ParticipationResult Failed(Outcome outcome, std::string message = {}, std::string field = {}) {
    ParticipationResult result;
    result.outcome = outcome;
    result.message = std::move(message);
    result.field = std::move(field);
    return result;
}

bool IsOver(std::string_view status) {
    return status == kParticipantDeclined || status == kParticipantLeft
        || status == kParticipantRemoved;
}

// Locks the session. False when there isn't one or it's over.
bool LockOpenSession(Transaction& transaction, DatabaseHelper databaseHelper, int64_t sessionId) {
    const KeyValueTable row =
        TableHelpers::LiveSessions(databaseHelper).LockSession(transaction, sessionId);
    return !row.empty() && LiveSessionFromKeyValueTable(row).IsOpen();
}

constexpr const char* kSessionOver = "This session is over.";

}  // namespace

ParticipationService::ParticipationService(
    DatabaseHelper databaseHelper, Secrets::SecretsHelperPtr secrets)
    : databaseHelper_(databaseHelper), secrets_(std::move(secrets)) {}

bool ParticipationService::CanMove(std::string_view from, std::string_view to) {
    if (from == kParticipantRequested) {
        return to == kParticipantInvited || to == kParticipantDeclined || to == kParticipantLeft;
    }
    if (from == kParticipantInvited) {
        return to == kParticipantOnStage || IsOver(to);
    }
    return from == kParticipantOnStage && (to == kParticipantLeft || to == kParticipantRemoved);
}

std::optional<ParticipantRecord> ParticipationService::Find(
    Transaction& transaction, int64_t sessionId, int64_t personId) const {
    const KeyValueTable row = TableHelpers::LiveParticipants(databaseHelper_)
        .FindLatest(transaction, sessionId, personId);
    return row.empty() ? std::nullopt
                       : std::optional<ParticipantRecord>(ParticipantFromKeyValueTable(row));
}

ParticipationResult ParticipationService::Request(
    Transaction& transaction, int64_t sessionId, int64_t personId, const ConsentInput& consent) {
    if (!LockOpenSession(transaction, databaseHelper_, sessionId)) {
        return Failed(Outcome::Refused, kSessionOver);
    }
    const LiveSettings settings(transaction, secrets_);
    if (!consent.agreesToRecording) {
        return Failed(Outcome::Invalid, "To join, you have to agree to being recorded.",
            "agrees_to_recording");
    }
    if (!consent.agreesToBeingShown) {
        return Failed(Outcome::Invalid, "To join, you have to agree to being shown.",
            "agrees_to_being_shown");
    }
    if (settings.AsksGuestsToConfirmAdult() && !consent.confirmsAdult) {
        return Failed(Outcome::Invalid, "To join, you have to confirm that you are 18 or older.",
            "confirms_adult");
    }
    // Agreeing to an older wording isn't agreeing to this one.
    if (consent.version != settings.ConsentVersion()) {
        return Failed(Outcome::Invalid,
            "What you agree to has changed. Read it again before you ask to join.",
            "consent_version");
    }
    const std::optional<ParticipantRecord> latest = Find(transaction, sessionId, personId);
    if (latest.has_value() && !IsOver(latest->status)) {
        return Failed(Outcome::Refused, "You have asked to join already.");
    }
    if (latest.has_value() && latest->status == kParticipantRemoved) {
        return Failed(Outcome::Refused, "The host has closed this session to you.");
    }
    TableHelpers::LiveParticipants table(databaseHelper_);
    const int64_t id = table.AddParticipant(transaction, {
        { std::string(kLiveParticipantsSessionId), StringFromInt(sessionId) },
        { std::string(kLiveParticipantsPersonId), StringFromInt(personId) },
        { std::string(kLiveParticipantsStatus), std::string(kParticipantRequested) },
        { std::string(kLiveParticipantsIsOpen), "true" },
        { std::string(kLiveParticipantsAgreedToRecording), "true" },
        { std::string(kLiveParticipantsAgreedToBeingShown), "true" },
        { std::string(kLiveParticipantsConfirmedAdult), consent.confirmsAdult ? "true" : "false" },
        { std::string(kLiveParticipantsConsentedAt),
          transaction.RunSqlStatementReturningOneValue("SELECT now_us()") },
        { std::string(kLiveParticipantsConsentVersion), consent.version },
    });
    ParticipationResult result;
    result.participant = ParticipantFromKeyValueTable(table.GetParticipant(transaction, id));
    return result;
}

ParticipationResult ParticipationService::Move(
    Transaction& transaction, const ParticipantRecord& participant, std::string_view to) {
    if (!CanMove(participant.status, to)) {
        return Failed(Outcome::Refused,
            IsOver(participant.status) ? "This request is over already."
                                       : "That can't be done from where this guest is now.");
    }
    TableHelpers::LiveParticipants table(databaseHelper_);
    if ((to == kParticipantInvited || to == kParticipantOnStage) && !participant.HasConsented()) {
        return Failed(Outcome::Refused, "This guest hasn't agreed to being recorded and shown.");
    }
    if (to == kParticipantInvited
        && table.CountWithTheHost(transaction, participant.sessionId)
            >= LiveSettings(transaction, secrets_).StageLimit()) {
        return Failed(Outcome::Refused, "The stage is full. Take somebody off first.");
    }
    table.SetStatus(transaction, participant.id, to);
    if (IsOver(to)) {
        TableHelpers::LiveSignals(databaseHelper_).DeleteForParticipant(transaction, participant.id);
        TableHelpers::LiveGuestViewKeys(databaseHelper_)
            .RevokeForParticipant(transaction, participant.id);
    }
    ParticipationResult result;
    result.participant =
        ParticipantFromKeyValueTable(table.GetParticipant(transaction, participant.id));
    return result;
}

ParticipationResult ParticipationService::Enter(
    Transaction& transaction, int64_t sessionId, int64_t personId) {
    const bool isOpen = LockOpenSession(transaction, databaseHelper_, sessionId);
    const std::optional<ParticipantRecord> own = Find(transaction, sessionId, personId);
    if (!own.has_value()) {
        return Failed(Outcome::NotFound);
    }
    if (!isOpen) {
        return Failed(Outcome::Refused, kSessionOver);
    }
    return Move(transaction, *own, kParticipantOnStage);
}

ParticipationResult ParticipationService::Leave(
    Transaction& transaction, int64_t sessionId, int64_t personId) {
    LockOpenSession(transaction, databaseHelper_, sessionId);
    const std::optional<ParticipantRecord> own = Find(transaction, sessionId, personId);
    if (!own.has_value()) {
        return Failed(Outcome::NotFound);
    }
    if (IsOver(own->status)) {
        ParticipationResult result;
        result.participant = *own;
        return result;
    }
    return Move(transaction, *own, kParticipantLeft);
}

ParticipationResult ParticipationService::MoveById(
    Transaction& transaction, int64_t participantId, std::string_view to) {
    const TableHelpers::LiveParticipants table(databaseHelper_);
    const KeyValueTable before = table.GetParticipant(transaction, participantId);
    if (before.empty()) {
        return Failed(Outcome::NotFound);
    }
    // A row never changes session, so this is the lock to take; the status is read
    // again once it's held.
    if (!LockOpenSession(
            transaction, databaseHelper_, ParticipantFromKeyValueTable(before).sessionId)) {
        return Failed(Outcome::Refused, kSessionOver);
    }
    const KeyValueTable row = table.GetParticipant(transaction, participantId);
    return row.empty() ? Failed(Outcome::NotFound)
                       : Move(transaction, ParticipantFromKeyValueTable(row), to);
}

ParticipationResult ParticipationService::Invite(Transaction& transaction, int64_t participantId) {
    return MoveById(transaction, participantId, kParticipantInvited);
}

ParticipationResult ParticipationService::Decline(Transaction& transaction, int64_t participantId) {
    return MoveById(transaction, participantId, kParticipantDeclined);
}

ParticipationResult ParticipationService::SendBack(Transaction& transaction, int64_t participantId) {
    return MoveById(transaction, participantId, kParticipantLeft);
}

ParticipationResult ParticipationService::Remove(Transaction& transaction, int64_t participantId) {
    return MoveById(transaction, participantId, kParticipantRemoved);
}

std::vector<ParticipantRecord> ParticipationService::List(
    Transaction& transaction, int64_t sessionId) const {
    std::vector<ParticipantRecord> participants;
    for (const KeyValueTable& row :
         TableHelpers::LiveParticipants(databaseHelper_).ListForSession(transaction, sessionId)) {
        participants.push_back(ParticipantFromKeyValueTable(row));
    }
    return participants;
}

std::vector<std::string> ParticipationService::OthersOnStage(
    Transaction& transaction, const ParticipantRecord& guest) const {
    std::vector<std::string> names;
    if (guest.status != kParticipantOnStage) {
        return names;
    }
    for (const ParticipantRecord& other : List(transaction, guest.sessionId)) {
        if (other.status == kParticipantOnStage && other.id != guest.id) {
            names.push_back(other.name);
        }
    }
    return names;
}

}  // namespace Live
