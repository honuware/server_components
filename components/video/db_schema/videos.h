#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// One video in the catalog: what it is, whose it is, and who may watch.
	// Where it's hosted is video_sources; who holds access when visibility is
	// `permission` is video_access_permissions.
	//
	// The poster is NOT a column here. It is the video's photo in the photo
	// tables (the seed lists `videos` in photo_support_tables), so the existing
	// upload, scaled-photo and delete routes work for it. A foreign key onto
	// source_photos would be wrong besides: every foreign key this schema
	// generates is ON DELETE CASCADE, so replacing a poster would delete the video.
	inline constexpr std::string_view kVideosTable = "videos";
	inline constexpr std::string_view kVideosId = "id";
	inline constexpr std::string_view kVideosTitle = "title";
	inline constexpr std::string_view kVideosDescription = "description";
	inline constexpr std::string_view kVideosOwnerPersonId = "owner_person_id";
	inline constexpr std::string_view kVideosStatus = "status";
	inline constexpr std::string_view kVideosVisibility = "visibility";
	// Null while the length isn't known.
	inline constexpr std::string_view kVideosDurationMs = "duration_ms";
	// Microseconds since epoch, like every other *_at column.
	inline constexpr std::string_view kVideosCreatedAt = "created_at";
	inline constexpr std::string_view kVideosUpdatedAt = "updated_at";
	// The video's category (db_schema/video_library.h), or null for none.
	inline constexpr std::string_view kVideosCategoryId = "category_id";
	// When the video first went on the site, that is, first became `ready`. Null
	// for one that never has; archiving it and putting it back doesn't change it.
	// Video::VideoService sets it. A row made ready some other way has none, and
	// the library then goes by created_at.
	inline constexpr std::string_view kVideosAddedAt = "added_at";

	// kVideosStatus. Only a `ready` video is shown to anyone but its owner and
	// the people who manage videos.
	inline constexpr std::string_view kVideoStatusDraft = "draft";
	inline constexpr std::string_view kVideoStatusReady = "ready";
	inline constexpr std::string_view kVideoStatusArchived = "archived";

	// kVideosVisibility: who may watch a ready video.
	inline constexpr std::string_view kVideoVisibilityPrivate = "private";
	inline constexpr std::string_view kVideoVisibilityLink = "link";
	inline constexpr std::string_view kVideoVisibilitySignedIn = "signed_in";
	inline constexpr std::string_view kVideoVisibilityPermission = "permission";
	inline constexpr std::string_view kVideoVisibilityPublic = "public";

	// The permission that adds, changes and shares videos. Always looked up by
	// this name, never by ID (PopulateVideoSeedData creates it).
	inline constexpr std::string_view kPermissionManageVideos = "manage_videos";
	inline constexpr std::string_view kPermissionManageVideosDescription =
		"Add, change, delete and share videos, and watch every one of them.";

	void MakeVideosTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
