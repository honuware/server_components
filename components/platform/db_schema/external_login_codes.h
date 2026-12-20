#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// VAMP Phase 22.1: the one-time code that carries a verified provider
	// identity from the shared sign-in address to the studio's own site. The
	// shared address writes it (through the studio's TenantResources); the
	// studio's finish endpoint swaps it for a session.
	//
	// A credential: only the hash of the code is stored, the table is never in
	// an admin list, and a code works once, for five minutes, on the site it
	// was made for.
	inline constexpr std::string_view kExternalLoginCodesTable = "external_login_codes";
	inline constexpr std::string_view kExternalLoginCodesId = "id";
	// Hex of the generic hash of the code. The code itself is never stored.
	inline constexpr std::string_view kExternalLoginCodesCodeHash = "code_hash";
	inline constexpr std::string_view kExternalLoginCodesProvider = "provider";
	inline constexpr std::string_view kExternalLoginCodesSubject = "subject";
	inline constexpr std::string_view kExternalLoginCodesEmail = "email";
	// Whether the provider vouched for the address (Google's email_verified).
	// Microsoft's address is never vouched for, whatever its token says.
	inline constexpr std::string_view kExternalLoginCodesEmailVerified = "email_verified";
	// The name the provider gave, to prefill the new-account step.
	inline constexpr std::string_view kExternalLoginCodesFirstName = "first_name";
	inline constexpr std::string_view kExternalLoginCodesLastName = "last_name";
	// The site this code was made for. The finish endpoint refuses it on any other.
	inline constexpr std::string_view kExternalLoginCodesSiteKey = "site_key";
	inline constexpr std::string_view kExternalLoginCodesExpiresUs = "expires_us";
	// Null until the code is used; then the time it was.
	inline constexpr std::string_view kExternalLoginCodesUsedUs = "used_us";
	inline constexpr std::string_view kExternalLoginCodesCreatedUs = "created_us";

	void MakeExternalLoginCodesTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
