#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// VAMP parity Phase 12: the audit of one person merged into another. One row
	// per merge, written in the same transaction that moves the rows, so a merge
	// either happened completely and is recorded here, or did not happen.
	//
	// The person ids are plain numbers, not foreign keys, for two reasons: the
	// record has to outlive a later DeletePerson, and a foreign key would make
	// the merge walk (which moves every row that points at a person) move the
	// audit rows too.
	//
	// It holds names and an email address, so it is left out of every list the
	// generic CRUD endpoints take their tables from.
	inline constexpr std::string_view kPersonMergesTable = "person_merges";
	inline constexpr std::string_view kPersonMergesId = "id";
	// The account that was kept, and that now holds the duplicate's rows.
	inline constexpr std::string_view kPersonMergesKeptPersonId = "kept_person_id";
	// The account that was merged away. At most one merge per duplicate.
	inline constexpr std::string_view kPersonMergesDuplicatePersonId = "duplicate_person_id";
	// What the duplicate's row held when it was merged. The row itself is kept
	// but deactivated (its email is replaced), so these are the only record of
	// the address and the name.
	inline constexpr std::string_view kPersonMergesDuplicateEmail = "duplicate_email";
	inline constexpr std::string_view kPersonMergesDuplicateFirstName = "duplicate_first_name";
	inline constexpr std::string_view kPersonMergesDuplicateLastName = "duplicate_last_name";
	// Who asked for it. Null when there was no signed-in person (a script).
	inline constexpr std::string_view kPersonMergesMergedByPersonId = "merged_by_person_id";
	inline constexpr std::string_view kPersonMergesMergedAt = "merged_at";
	// JSON: for each table and column, how many rows moved, were deleted, or
	// were dropped because the kept account already had the same row.
	inline constexpr std::string_view kPersonMergesCountsJson = "counts_json";

	void MakePersonMergesTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
