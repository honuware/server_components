#pragma once

#include <string>
#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// What is said in a video, a line at a time. A video has one transcript, in one
	// language, and its lines go with it when it's deleted.
	//
	// Not registered for the admin tables: the words of a private video are in it,
	// and only the routes ask who may watch that video.
	inline constexpr std::string_view kVideoTranscriptLinesTable = "video_transcript_lines";
	inline constexpr std::string_view kVideoTranscriptLinesId = "id";
	inline constexpr std::string_view kVideoTranscriptLinesVideoId = "video_id";
	// A language tag: "en", "pt-BR".
	inline constexpr std::string_view kVideoTranscriptLinesLanguage = "language";
	inline constexpr std::string_view kVideoTranscriptLinesStartMs = "start_ms";
	inline constexpr std::string_view kVideoTranscriptLinesEndMs = "end_ms";
	inline constexpr std::string_view kVideoTranscriptLinesWords = "words";

	// How often a search of the transcripts found nothing, by its words and the
	// day. There is no column for who searched, and none may be added.
	inline constexpr std::string_view kVideoSearchTotalsTable = "video_search_totals";
	inline constexpr std::string_view kVideoSearchTotalsId = "id";
	// In the site's time zone.
	inline constexpr std::string_view kVideoSearchTotalsDay = "day";
	// In lower case, with one space between words.
	inline constexpr std::string_view kVideoSearchTotalsWords = "words";
	inline constexpr std::string_view kVideoSearchTotalsSearchCount = "search_count";

	void MakeVideoTranscriptLinesTable(DatabaseInfo databaseInfo);
	void MakeVideoSearchTotalsTable(DatabaseInfo databaseInfo);

	// The SQL that turns a column of words into what a search is matched against:
	// each word as it was said, and its English stem. A slash parts words. The index is on this very
	// expression, and Postgres uses it only for a query that repeats it exactly.
	std::string SearchableWords(std::string_view column);

	// The index for searching words, and the one that reads a video's lines in order.
	void CreateVideoTranscriptIndexes(Transaction& transaction);

}  // namespace DbSchema
