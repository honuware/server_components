#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Adds the video tables to a DatabaseInfo that already holds the framework's
	// (MakeFrameworkTables): they have foreign keys onto people and permissions.
	// An app that uses video calls it beside MakeFrameworkTables.
	void MakeVideoTables(DatabaseInfo databaseInfo);

}  // namespace DbSchema
