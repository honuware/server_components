#include "business_logic/live/live_records.h"

#include <string_view>

#include "db_schema/live_participants.h"
#include "db_schema/live_sessions.h"

namespace Live {

namespace {

const std::string& Text(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

int64_t Number(const KeyValueTable& row, std::string_view column) {
    return std::stoll(Text(row, column));
}

std::optional<int64_t> OptionalNumber(const KeyValueTable& row, std::string_view column) {
    const std::string& text = Text(row, column);
    return text.empty() ? std::nullopt : std::optional<int64_t>(std::stoll(text));
}

}  // namespace

bool LiveSessionRecord::IsOpen() const {
    return status == DbSchema::kLiveStatusScheduled || status == DbSchema::kLiveStatusLive;
}

bool ParticipantRecord::IsWithTheHost() const {
    return status == DbSchema::kParticipantInvited || status == DbSchema::kParticipantOnStage;
}

bool ParticipantRecord::HasConsented() const {
    return agreedToRecording && agreedToBeingShown && consentedAtUs.has_value()
        && !consentVersion.empty();
}

LiveSessionRecord LiveSessionFromKeyValueTable(const KeyValueTable& row) {
    LiveSessionRecord session;
    session.id = Number(row, DbSchema::kLiveSessionsId);
    session.title = Text(row, DbSchema::kLiveSessionsTitle);
    session.description = Text(row, DbSchema::kLiveSessionsDescription);
    session.scheduledStartAtUs = Number(row, DbSchema::kLiveSessionsScheduledStartAt);
    session.status = Text(row, DbSchema::kLiveSessionsStatus);
    session.provider = Text(row, DbSchema::kLiveSessionsProvider);
    session.broadcastId = Text(row, DbSchema::kLiveSessionsBroadcastId);
    session.visibility = Text(row, DbSchema::kLiveSessionsVisibility);
    session.videoId = OptionalNumber(row, DbSchema::kLiveSessionsVideoId);
    session.startedAtUs = OptionalNumber(row, DbSchema::kLiveSessionsStartedAt);
    session.endedAtUs = OptionalNumber(row, DbSchema::kLiveSessionsEndedAt);
    session.createdAtUs = Number(row, DbSchema::kLiveSessionsCreatedAt);
    session.updatedAtUs = Number(row, DbSchema::kLiveSessionsUpdatedAt);
    return session;
}

ParticipantRecord ParticipantFromKeyValueTable(const KeyValueTable& row) {
    ParticipantRecord participant;
    participant.id = Number(row, DbSchema::kLiveParticipantsId);
    participant.sessionId = Number(row, DbSchema::kLiveParticipantsSessionId);
    participant.personId = Number(row, DbSchema::kLiveParticipantsPersonId);
    const std::string& first = row.at("first_name");
    const std::string& last = row.at("last_name");
    participant.name = first + (first.empty() || last.empty() ? "" : " ") + last;
    participant.status = Text(row, DbSchema::kLiveParticipantsStatus);
    participant.agreedToRecording = Text(row, DbSchema::kLiveParticipantsAgreedToRecording) == "t";
    participant.agreedToBeingShown = Text(row, DbSchema::kLiveParticipantsAgreedToBeingShown) == "t";
    participant.confirmedAdult = Text(row, DbSchema::kLiveParticipantsConfirmedAdult) == "t";
    participant.consentedAtUs = OptionalNumber(row, DbSchema::kLiveParticipantsConsentedAt);
    participant.consentVersion = Text(row, DbSchema::kLiveParticipantsConsentVersion);
    participant.requestedAtUs = Number(row, DbSchema::kLiveParticipantsRequestedAt);
    participant.invitedAtUs = OptionalNumber(row, DbSchema::kLiveParticipantsInvitedAt);
    participant.onStageAtUs = OptionalNumber(row, DbSchema::kLiveParticipantsOnStageAt);
    participant.closedAtUs = OptionalNumber(row, DbSchema::kLiveParticipantsClosedAt);
    return participant;
}

}  // namespace Live
