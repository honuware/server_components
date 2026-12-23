#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Who may watch a video whose visibility is `permission`: a holder of any of
	// the permissions listed for it.
	inline constexpr std::string_view kVideoAccessPermissionsTable = "video_access_permissions";
	inline constexpr std::string_view kVideoAccessPermissionsId = "id";
	inline constexpr std::string_view kVideoAccessPermissionsVideoId = "video_id";
	inline constexpr std::string_view kVideoAccessPermissionsPermissionId = "permission_id";

	void MakeVideoAccessPermissionsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
