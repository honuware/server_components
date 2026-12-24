#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Adds the live tables to a DatabaseInfo that already holds the framework's and
	// the video ones (MakeFrameworkTables, MakeVideoTables). An app that uses live
	// sessions calls it beside them.
	void MakeLiveTables(DatabaseInfo databaseInfo);

}  // namespace DbSchema
