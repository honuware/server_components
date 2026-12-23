#include "live_signals.h"

#include <string>

#include "db_schema/live_participants.h"
#include "db_schema/live_sessions.h"
#include "db_schema/people.h"

namespace DbSchema {

	void MakeLiveSignalsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kLiveSignalsTable);
		databaseInfo.AddColumnPrimaryKey(
			kLiveSignalsTable, kLiveSignalsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kLiveSessionsTable, kLiveSessionsId, kLiveSignalsTable, kLiveSignalsSessionId);
		databaseInfo.AddColumnForeignKeyRef(
			kLiveParticipantsTable, kLiveParticipantsId,
			kLiveSignalsTable, kLiveSignalsParticipantId);
		for (std::string_view column : { kLiveSignalsSender, kLiveSignalsRecipient,
				 kLiveSignalsKind, kLiveSignalsBody }) {
			databaseInfo.AddColumnSimple(kLiveSignalsTable, column, DB_TYPE_STRING);
		}
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveSignalsTable, kLiveSignalsCreatedAt, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
		const std::string parties = " IN ('" + std::string(kSignalPartyGuest) + "', '"
			+ std::string(kSignalPartyHost) + "', '" + std::string(kSignalPartyView) + "')";
		databaseInfo.AddCheckConstraint(
			kLiveSignalsTable, "live_signals_sender_check",
			std::string(kLiveSignalsSender) + parties);
		databaseInfo.AddCheckConstraint(
			kLiveSignalsTable, "live_signals_recipient_check",
			std::string(kLiveSignalsRecipient) + parties);
		databaseInfo.AddCheckConstraint(
			kLiveSignalsTable, "live_signals_kind_check",
			std::string(kLiveSignalsKind) + " IN ('" + std::string(kSignalKindOffer)
				+ "', '" + std::string(kSignalKindAnswer)
				+ "', '" + std::string(kSignalKindCandidate)
				+ "', '" + std::string(kSignalKindBye) + "')");
	}

	void MakeLiveGuestViewKeysTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kLiveGuestViewKeysTable);
		databaseInfo.AddColumnPrimaryKey(
			kLiveGuestViewKeysTable, kLiveGuestViewKeysId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kLiveParticipantsTable, kLiveParticipantsId,
			kLiveGuestViewKeysTable, kLiveGuestViewKeysParticipantId);
		databaseInfo.AddColumnSimple(
			kLiveGuestViewKeysTable, kLiveGuestViewKeysKeyHash, DB_TYPE_STRING);
		databaseInfo.AddUniqueConstraint(kLiveGuestViewKeysTable, kLiveGuestViewKeysKeyHash);
		databaseInfo.AddColumnForeignKeyRef(
			kPeopleTable, kPeopleId,
			kLiveGuestViewKeysTable, kLiveGuestViewKeysCreatedByPersonId);
		databaseInfo.AddColumnNotNullableWithDefault(
			kLiveGuestViewKeysTable, kLiveGuestViewKeysCreatedAt, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultNow);
		databaseInfo.AddColumnNullable(
			kLiveGuestViewKeysTable, kLiveGuestViewKeysRevokedAt, DB_TYPE_BIGINT);
	}

	void CreateLiveSignalsIndexes(Transaction& transaction) {
		transaction.RunSqlStatement(
			"CREATE INDEX IF NOT EXISTS live_signals_session_id_idx "
			"ON live_signals (live_session_id, recipient, id)");
		transaction.RunSqlStatement(
			"CREATE INDEX IF NOT EXISTS live_signals_created_at_idx ON live_signals (created_at)");
	}

}  // namespace DbSchema
