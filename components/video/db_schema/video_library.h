#pragma once

#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Finding videos (Video Streaming Platform, part 13): what a video is filed
	// under, and what each person has watched and saved. None of these is
	// registered for the admin tables: every foreign key this schema generates is
	// ON DELETE CASCADE, so deleting a category there would delete its videos, and
	// what someone watched is nobody else's to read.

	// A video has one category or none (videos.category_id).
	inline constexpr std::string_view kVideoCategoriesTable = "video_categories";
	inline constexpr std::string_view kVideoCategoriesId = "id";
	// CITEXT and unique: "Rope" and "rope" are one category.
	inline constexpr std::string_view kVideoCategoriesName = "name";
	inline constexpr std::string_view kVideoCategoriesSortOrder = "sort_order";

	// The people a video is taught by. One row for each pair.
	inline constexpr std::string_view kVideoInstructorsTable = "video_instructors";
	inline constexpr std::string_view kVideoInstructorsId = "id";
	inline constexpr std::string_view kVideoInstructorsVideoId = "video_id";
	inline constexpr std::string_view kVideoInstructorsPersonId = "person_id";
	inline constexpr std::string_view kVideoInstructorsSortOrder = "sort_order";

	inline constexpr std::string_view kVideoTagsTable = "video_tags";
	inline constexpr std::string_view kVideoTagsId = "id";
	// CITEXT, unique, and kept without outer spaces by a check constraint.
	inline constexpr std::string_view kVideoTagsName = "name";

	// One row for each video and tag.
	inline constexpr std::string_view kVideoTagAssignmentsTable = "video_tag_assignments";
	inline constexpr std::string_view kVideoTagAssignmentsId = "id";
	inline constexpr std::string_view kVideoTagAssignmentsVideoId = "video_id";
	inline constexpr std::string_view kVideoTagAssignmentsTagId = "tag_id";
	// The video's place under the tag, lowest first; null when it has none.
	inline constexpr std::string_view kVideoTagAssignmentsPosition = "position";

	// How far one person got in one video. One row for each pair.
	inline constexpr std::string_view kVideoWatchesTable = "video_watches";
	inline constexpr std::string_view kVideoWatchesId = "id";
	inline constexpr std::string_view kVideoWatchesPersonId = "person_id";
	inline constexpr std::string_view kVideoWatchesVideoId = "video_id";
	inline constexpr std::string_view kVideoWatchesPositionMs = "position_ms";
	inline constexpr std::string_view kVideoWatchesLastWatchedAt = "last_watched_at";
	// Null until they finish it.
	inline constexpr std::string_view kVideoWatchesFinishedAt = "finished_at";

	// A video someone saved. One row for each pair.
	inline constexpr std::string_view kVideoSavesTable = "video_saves";
	inline constexpr std::string_view kVideoSavesId = "id";
	inline constexpr std::string_view kVideoSavesPersonId = "person_id";
	inline constexpr std::string_view kVideoSavesVideoId = "video_id";
	inline constexpr std::string_view kVideoSavesCreatedAt = "created_at";

	// A stack of filters someone named. A person's names are their own.
	inline constexpr std::string_view kVideoSavedViewsTable = "video_saved_views";
	inline constexpr std::string_view kVideoSavedViewsId = "id";
	inline constexpr std::string_view kVideoSavedViewsPersonId = "person_id";
	inline constexpr std::string_view kVideoSavedViewsName = "name";
	// The stack and search as the library routes take them, as JSON text.
	inline constexpr std::string_view kVideoSavedViewsStack = "stack";
	inline constexpr std::string_view kVideoSavedViewsCreatedAt = "created_at";

	void MakeVideoCategoriesTable(DatabaseInfo databaseInfo);
	void MakeVideoInstructorsTable(DatabaseInfo databaseInfo);
	void MakeVideoTagsTable(DatabaseInfo databaseInfo);
	void MakeVideoTagAssignmentsTable(DatabaseInfo databaseInfo);
	void MakeVideoWatchesTable(DatabaseInfo databaseInfo);
	void MakeVideoSavesTable(DatabaseInfo databaseInfo);
	void MakeVideoSavedViewsTable(DatabaseInfo databaseInfo);

	// The indexes the library's queries look rows up by, which the unique
	// constraints (each leading with the video or the person) don't give. Adds
	// only what's missing.
	void CreateVideoLibraryIndexes(Transaction& transaction);

}  // namespace DbSchema
