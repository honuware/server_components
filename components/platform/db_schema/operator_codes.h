#pragma once

#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

// The second sign-in code of the platform's own administrators, which opens the
// console. Both tables live ONLY in the control database (MakeControlDatabaseInfo),
// so no site's database, the platform site's included, says who may open it.
inline constexpr std::string_view kOperatorCodesTable = "operator_codes";
inline constexpr std::string_view kOperatorCodesId = "id";
// The person's id in the PLATFORM SITE's `people`: another database, so no
// foreign key.
inline constexpr std::string_view kOperatorCodesPersonId = "person_id";
// The authenticator's key in base32, encrypted by Secrets::SecretsAtRest.
inline constexpr std::string_view kOperatorCodesSecret = "secret";
// When the first right code proved the authenticator works. NULL until then.
inline constexpr std::string_view kOperatorCodesConfirmedUs = "confirmed_us";
// The 30-second step of the last code used: only a later one is accepted.
inline constexpr std::string_view kOperatorCodesLastUsedStep = "last_used_step";
// The SHA-256 (hex) of each recovery code not used yet, separated by spaces.
inline constexpr std::string_view kOperatorCodesRecoveryCodeHashes = "recovery_code_hashes";
// Wrong codes in a row, and until when checks are refused after five.
inline constexpr std::string_view kOperatorCodesFailedChecks = "failed_checks";
inline constexpr std::string_view kOperatorCodesLockedUntilUs = "locked_until_us";
inline constexpr std::string_view kOperatorCodesCreatedUs = "created_us";

// The sign-in sessions the console is open for.
inline constexpr std::string_view kOperatorSessionsTable = "operator_sessions";
inline constexpr std::string_view kOperatorSessionsId = "id";
// The SHA-256 (hex) of the platform site's session token, never the token.
inline constexpr std::string_view kOperatorSessionsSessionHash = "session_hash";
inline constexpr std::string_view kOperatorSessionsPersonId = "person_id";
inline constexpr std::string_view kOperatorSessionsOpenedUs = "opened_us";
inline constexpr std::string_view kOperatorSessionsExpiresUs = "expires_us";

void MakeOperatorCodesTable(DatabaseInfo databaseInfo);
void MakeOperatorSessionsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
