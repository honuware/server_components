#pragma once

#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// A link that opens one video for whoever has it.
	//
	// The token hash is a credential. Like password_reset_tokens, this table is
	// schema only: it is NEVER registered in admin_top_level_tables,
	// admin_nested_tables or allowed_tables, so no generic CRUD endpoint can
	// read a row, and its hash is on the redaction list besides.
	inline constexpr std::string_view kVideoShareLinksTable = "video_share_links";
	inline constexpr std::string_view kVideoShareLinksId = "id";
	inline constexpr std::string_view kVideoShareLinksVideoId = "video_id";
	// Hex of the generic hash of the token the link carries. The token itself is
	// never stored.
	inline constexpr std::string_view kVideoShareLinksTokenHash = "token_hash";
	// Microseconds since epoch. Null means it never expires.
	inline constexpr std::string_view kVideoShareLinksExpiresAt = "expires_at";
	// When it was turned off. Null while it works.
	inline constexpr std::string_view kVideoShareLinksRevokedAt = "revoked_at";
	inline constexpr std::string_view kVideoShareLinksCreatedByPersonId = "created_by_person_id";
	inline constexpr std::string_view kVideoShareLinksCreatedAt = "created_at";

	void MakeVideoShareLinksTable(DatabaseInfo databaseInfo);

	// The lookup by video. (The unique hash has its own index.) Safe to run twice.
	void CreateVideoShareLinksIndexes(Transaction& transaction);

}  // namespace DbSchema
