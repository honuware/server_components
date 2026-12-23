#include "live_participants.h"

#include <string>

#include "db_schema/live_sessions.h"
#include "db_schema/people.h"

namespace DbSchema {

	void MakeLiveParticipantsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kLiveParticipantsTable);
		databaseInfo.AddColumnPrimaryKey(
			kLiveParticipantsTable, kLiveParticipantsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kLiveSessionsTable, kLiveSessionsId,
			kLiveParticipantsTable, kLiveParticipantsSessionId);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId, kLiveParticipantsTable, kLiveParticipantsPersonId);
		databaseInfo.AddColumnSimple(
			kLiveParticipantsTable, kLiveParticipantsStatus, DB_TYPE_STRING);
		databaseInfo.AddColumnNullable(
			kLiveParticipantsTable, kLiveParticipantsIsOpen, DB_TYPE_BOOL);
		for (std::string_view flag : { kLiveParticipantsAgreedToRecording,
				 kLiveParticipantsAgreedToBeingShown, kLiveParticipantsConfirmedAdult }) {
			databaseInfo.AddColumnNotNullableWithDefault(
				kLiveParticipantsTable, flag, DB_TYPE_BOOL, kDatabaseInfoDefaultFalse);
		}
		databaseInfo.AddColumnNullable(
			kLiveParticipantsTable, kLiveParticipantsConsentedAt, DB_TYPE_BIGINT);
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveParticipantsTable, kLiveParticipantsConsentVersion, DB_TYPE_STRING, "''");
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveParticipantsTable, kLiveParticipantsRequestedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		for (std::string_view time : { kLiveParticipantsInvitedAt, kLiveParticipantsOnStageAt,
				 kLiveParticipantsClosedAt, kLiveParticipantsSignalMinuteAt }) {
			databaseInfo.AddColumnNullable(kLiveParticipantsTable, time, DB_TYPE_BIGINT);
		}
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveParticipantsTable, kLiveParticipantsSignalCount, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultZero);

		databaseInfo.AddUniqueConstraint(
			kLiveParticipantsTable, kLiveParticipantsSessionId, kLiveParticipantsPersonId,
			kLiveParticipantsIsOpen);
		const std::string status(kLiveParticipantsStatus);
		const std::string requested = "'" + std::string(kParticipantRequested) + "'";
		const std::string withTheHost = "'" + std::string(kParticipantInvited) + "', '"
			+ std::string(kParticipantOnStage) + "'";
		databaseInfo.AddCheckConstraint(
			kLiveParticipantsTable, "live_participants_status_check",
			status + " IN (" + requested + ", " + withTheHost + ", '"
				+ std::string(kParticipantDeclined) + "', '" + std::string(kParticipantLeft)
				+ "', '" + std::string(kParticipantRemoved) + "')");
		databaseInfo.AddCheckConstraint(
			kLiveParticipantsTable, "live_participants_is_open_check",
			"CASE WHEN " + status + " IN (" + requested + ", " + withTheHost + ") "
				"THEN is_open IS TRUE ELSE is_open IS NULL END");
		// The last word on consent: whatever a route or a script does, nobody is
		// invited or on stage without having agreed.
		databaseInfo.AddCheckConstraint(
			kLiveParticipantsTable, "live_participants_consent_check",
			status + " NOT IN (" + withTheHost + ") OR (agreed_to_recording "
				"AND agreed_to_being_shown AND consented_at IS NOT NULL AND consent_version <> '')");
	}

}  // namespace DbSchema
