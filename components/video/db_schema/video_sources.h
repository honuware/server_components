#pragma once

#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Where a video is hosted. A video can have several, so moving to another
	// host only adds rows; the primary one is what plays.
	inline constexpr std::string_view kVideoSourcesTable = "video_sources";
	inline constexpr std::string_view kVideoSourcesId = "id";
	inline constexpr std::string_view kVideoSourcesVideoId = "video_id";
	inline constexpr std::string_view kVideoSourcesProvider = "provider";
	// The host's own ID for the video (YouTube), or its https address (a file or
	// an HLS playlist). Always text: a YouTube ID can be all digits, with zeros
	// in front that a number would lose.
	inline constexpr std::string_view kVideoSourcesExternalRef = "external_ref";
	// Empty for YouTube, whose player needs none.
	inline constexpr std::string_view kVideoSourcesMimeType = "mime_type";
	inline constexpr std::string_view kVideoSourcesIsPrimary = "is_primary";
	inline constexpr std::string_view kVideoSourcesCreatedAt = "created_at";

	inline constexpr std::string_view kVideoProviderYouTube = "youtube";
	inline constexpr std::string_view kVideoProviderFile = "file";
	inline constexpr std::string_view kVideoProviderHls = "hls";

	void MakeVideoSourcesTable(DatabaseInfo databaseInfo);

	// The unique index that lets a video have one primary source at most, and the
	// lookup by video. A partial index can't be described in a DatabaseInfo, so,
	// like the framework's own indexes, it is created after the table
	// (CreateVideoTables and the migration both call this). Safe to run twice.
	void CreateVideoSourcesIndexes(Transaction& transaction);

}  // namespace DbSchema
