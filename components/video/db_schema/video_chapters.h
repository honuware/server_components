#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// The kinds a chapter can be, which the people who manage videos can change.
	// Neither table is registered for the admin tables: every foreign key this
	// schema generates is ON DELETE CASCADE, so deleting a kind there would delete
	// its chapters. Video::ChapterService refuses to delete a kind in use.
	inline constexpr std::string_view kChapterKindsTable = "chapter_kinds";
	inline constexpr std::string_view kChapterKindsId = "id";
	inline constexpr std::string_view kChapterKindsName = "name";
	// The name of an icon the site's pages know, or "".
	inline constexpr std::string_view kChapterKindsIcon = "icon";
	inline constexpr std::string_view kChapterKindsSortOrder = "sort_order";

	// The named sections of a video. A chapter lasts until the next one starts.
	inline constexpr std::string_view kVideoChaptersTable = "video_chapters";
	inline constexpr std::string_view kVideoChaptersId = "id";
	inline constexpr std::string_view kVideoChaptersVideoId = "video_id";
	inline constexpr std::string_view kVideoChaptersStartMs = "start_ms";
	inline constexpr std::string_view kVideoChaptersTitle = "title";
	// Null for a chapter of no particular kind.
	inline constexpr std::string_view kVideoChaptersKindId = "chapter_kind_id";

	void MakeChapterKindsTable(DatabaseInfo databaseInfo);
	void MakeVideoChaptersTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
