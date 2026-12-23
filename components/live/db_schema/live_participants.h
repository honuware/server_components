#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// One viewer's path from asking to join a session on camera to being on stage
	// and off again, with what they agreed to. Asking again after it's over makes a
	// new row, so what was agreed each time is kept.
	inline constexpr std::string_view kLiveParticipantsTable = "live_participants";
	inline constexpr std::string_view kLiveParticipantsId = "id";
	inline constexpr std::string_view kLiveParticipantsSessionId = "live_session_id";
	inline constexpr std::string_view kLiveParticipantsPersonId = "person_id";
	inline constexpr std::string_view kLiveParticipantsStatus = "status";
	// True while the request is open (requested, invited or on stage) and null once
	// it's over, never false. With it in a unique constraint a person has one open
	// request per session. A plain constraint over a null, rather than an index with
	// a WHERE, because merging two accounts only knows how to move rows past a plain
	// one (PersonMerge); an app would otherwise need a rule for this table.
	inline constexpr std::string_view kLiveParticipantsIsOpen = "is_open";
	// What they agreed to, when, and which wording (its version) they were shown.
	inline constexpr std::string_view kLiveParticipantsAgreedToRecording = "agreed_to_recording";
	inline constexpr std::string_view kLiveParticipantsAgreedToBeingShown = "agreed_to_being_shown";
	inline constexpr std::string_view kLiveParticipantsConfirmedAdult = "confirmed_adult";
	inline constexpr std::string_view kLiveParticipantsConsentedAt = "consented_at";
	inline constexpr std::string_view kLiveParticipantsConsentVersion = "consent_version";
	inline constexpr std::string_view kLiveParticipantsRequestedAt = "requested_at";
	inline constexpr std::string_view kLiveParticipantsInvitedAt = "invited_at";
	inline constexpr std::string_view kLiveParticipantsOnStageAt = "on_stage_at";
	// When it was declined, left or removed.
	inline constexpr std::string_view kLiveParticipantsClosedAt = "closed_at";
	// How many live_signals went to and from this participant in the minute that
	// began then, for the limit on them.
	inline constexpr std::string_view kLiveParticipantsSignalMinuteAt = "signal_minute_at";
	inline constexpr std::string_view kLiveParticipantsSignalCount = "signal_count";

	// kLiveParticipantsStatus. Live::ParticipationService has the allowed moves.
	inline constexpr std::string_view kParticipantRequested = "requested";
	inline constexpr std::string_view kParticipantInvited = "invited";
	inline constexpr std::string_view kParticipantOnStage = "on_stage";
	inline constexpr std::string_view kParticipantDeclined = "declined";
	inline constexpr std::string_view kParticipantLeft = "left";
	inline constexpr std::string_view kParticipantRemoved = "removed";

	void MakeLiveParticipantsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
