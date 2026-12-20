#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// VAMP Phase 22.1: a person's linked Google or Microsoft sign-in. A person
	// may link one of each (or, rarely, two Google accounts); a provider's
	// account (provider + subject) links to at most one person.
	//
	// The subject is the provider's stable id for the account, never the email:
	// an email can change hands, a subject can't. Google's is the token's `sub`;
	// Microsoft's is the tenant id and object id joined as `<tid>.<oid>`,
	// because `sub` is only unique per application there.
	//
	// Not in the admin lists: the generic CRUD endpoints never read it. The
	// sign-in methods page reads it through TableHelpers::PersonExternalLogins.
	inline constexpr std::string_view kPersonExternalLoginsTable = "person_external_logins";
	inline constexpr std::string_view kPersonExternalLoginsId = "id";
	inline constexpr std::string_view kPersonExternalLoginsPersonId = "person_id";
	// One of the provider constants below.
	inline constexpr std::string_view kPersonExternalLoginsProvider = "provider";
	inline constexpr std::string_view kPersonExternalLoginsSubject = "subject";
	// The address the provider gave when the link was made or last used. For
	// display on My Account; never used to find an account again.
	inline constexpr std::string_view kPersonExternalLoginsEmail = "email";
	// Microseconds since epoch.
	inline constexpr std::string_view kPersonExternalLoginsLinkedUs = "linked_us";
	inline constexpr std::string_view kPersonExternalLoginsLastUsedUs = "last_used_us";

	inline constexpr std::string_view kExternalProviderGoogle = "google";
	inline constexpr std::string_view kExternalProviderMicrosoft = "microsoft";

	void MakePersonExternalLoginsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
