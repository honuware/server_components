#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// One broadcast: scheduled, live or over. Who may watch is a visibility, with
	// the words of videos.visibility (db_schema/videos.h) and the same rule
	// (Video::MayWatch); who holds access when it is `permission` is
	// live_session_permissions.
	//
	// None of the live tables is registered for the admin tables. The raw editor
	// would move a session backward or put somebody on camera who never agreed to
	// it; the routes don't.
	inline constexpr std::string_view kLiveSessionsTable = "live_sessions";
	inline constexpr std::string_view kLiveSessionsId = "id";
	inline constexpr std::string_view kLiveSessionsTitle = "title";
	inline constexpr std::string_view kLiveSessionsDescription = "description";
	// Microseconds since epoch, like every other *_at column.
	inline constexpr std::string_view kLiveSessionsScheduledStartAt = "scheduled_start_at";
	inline constexpr std::string_view kLiveSessionsStatus = "status";
	// Where it's broadcast and its ID there; both "" until that is known. The
	// provider is one of video_sources.provider's, so the same code plays both.
	inline constexpr std::string_view kLiveSessionsProvider = "provider";
	inline constexpr std::string_view kLiveSessionsBroadcastId = "broadcast_id";
	inline constexpr std::string_view kLiveSessionsVisibility = "visibility";
	// The recording, once there is one: a videos.id, or null. Not a foreign key:
	// every one this schema generates is ON DELETE CASCADE, so deleting the
	// recording would delete the session. An ID with no video is no recording.
	inline constexpr std::string_view kLiveSessionsVideoId = "video_id";
	inline constexpr std::string_view kLiveSessionsStartedAt = "started_at";
	inline constexpr std::string_view kLiveSessionsEndedAt = "ended_at";
	inline constexpr std::string_view kLiveSessionsCreatedAt = "created_at";
	inline constexpr std::string_view kLiveSessionsUpdatedAt = "updated_at";

	// kLiveSessionsStatus, which only moves forward: scheduled, live, ended; or
	// scheduled, cancelled.
	inline constexpr std::string_view kLiveStatusScheduled = "scheduled";
	inline constexpr std::string_view kLiveStatusLive = "live";
	inline constexpr std::string_view kLiveStatusEnded = "ended";
	inline constexpr std::string_view kLiveStatusCancelled = "cancelled";

	// The permissions that open a session whose visibility is `permission`.
	inline constexpr std::string_view kLiveSessionPermissionsTable = "live_session_permissions";
	inline constexpr std::string_view kLiveSessionPermissionsId = "id";
	inline constexpr std::string_view kLiveSessionPermissionsSessionId = "live_session_id";
	inline constexpr std::string_view kLiveSessionPermissionsPermissionId = "permission_id";

	void MakeLiveSessionsTable(DatabaseInfo databaseInfo);
	void MakeLiveSessionPermissionsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
