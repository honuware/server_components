#include "video_transcripts.h"

#include "db_schema/videos.h"

namespace DbSchema {

	void MakeVideoTranscriptLinesTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoTranscriptLinesTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoTranscriptLinesTable, kVideoTranscriptLinesId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnForeignKeyRef(
			kVideosTable, kVideosId, kVideoTranscriptLinesTable, kVideoTranscriptLinesVideoId);
		databaseInfo.AddColumnSimple(
			kVideoTranscriptLinesTable, kVideoTranscriptLinesLanguage, DB_TYPE_STRING);
		databaseInfo.AddColumnSimple(
			kVideoTranscriptLinesTable, kVideoTranscriptLinesStartMs, DB_TYPE_BIGINT);
		databaseInfo.AddColumnSimple(
			kVideoTranscriptLinesTable, kVideoTranscriptLinesEndMs, DB_TYPE_BIGINT);
		databaseInfo.AddColumnSimple(
			kVideoTranscriptLinesTable, kVideoTranscriptLinesWords, DB_TYPE_STRING);
		databaseInfo.AddCheckConstraint(
			kVideoTranscriptLinesTable, "video_transcript_lines_times_check",
			"start_ms >= 0 AND end_ms >= start_ms");
	}

	void MakeVideoSearchTotalsTable(DatabaseInfo databaseInfo) {
		databaseInfo.AddTable(kVideoSearchTotalsTable);
		databaseInfo.AddColumnPrimaryKey(
			kVideoSearchTotalsTable, kVideoSearchTotalsId, DB_TYPE_BIGSERIAL);
		databaseInfo.AddColumnSimple(
			kVideoSearchTotalsTable, kVideoSearchTotalsDay, DB_TYPE_DATE);
		databaseInfo.AddColumnSimple(
			kVideoSearchTotalsTable, kVideoSearchTotalsWords, DB_TYPE_STRING);
		databaseInfo.AddColumnNotNullableWithDefault(
			kVideoSearchTotalsTable, kVideoSearchTotalsSearchCount, DB_TYPE_BIGINT,
			kDatabaseInfoDefaultZero);
		// The day first: clearing the old ones goes by it.
		databaseInfo.AddUniqueConstraint(
			kVideoSearchTotalsTable, kVideoSearchTotalsDay, kVideoSearchTotalsWords);
	}

	std::string SearchableWords(std::string_view column) {
		// Postgres would read "hip/shoulder" as the path of a file, one word.
		const std::string words = "translate(" + std::string(column) + ", '/', ' ')";
		return "(to_tsvector('simple'::regconfig, " + words
			+ ") || to_tsvector('english'::regconfig, " + words + "))";
	}

	void CreateVideoTranscriptIndexes(Transaction& transaction) {
		transaction.RunSqlStatement(
			"CREATE INDEX IF NOT EXISTS video_transcript_lines_words_index "
			"ON video_transcript_lines USING GIN ("
			+ SearchableWords(kVideoTranscriptLinesWords) + ")");
		transaction.RunSqlStatement(
			"CREATE INDEX IF NOT EXISTS video_transcript_lines_video_id_index "
			"ON video_transcript_lines (video_id, start_ms)");
	}

}  // namespace DbSchema
