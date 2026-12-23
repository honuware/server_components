#include "make_live_tables.h"

#include "db_schema/live_participants.h"
#include "db_schema/live_sessions.h"
#include "db_schema/live_signals.h"

namespace DbSchema {

	void MakeLiveTables(DatabaseInfo databaseInfo) {
		MakeLiveSessionsTable(databaseInfo);
		MakeLiveSessionPermissionsTable(databaseInfo);
		MakeLiveParticipantsTable(databaseInfo);
		MakeLiveSignalsTable(databaseInfo);
		MakeLiveGuestViewKeysTable(databaseInfo);
	}

}  // namespace DbSchema
