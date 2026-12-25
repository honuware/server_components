#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

// How the platform's operators open a client's site. Both tables live ONLY in the
// control database (MakeControlDatabaseInfo).

// One row for each link an operator asked for. Its token works once, for 60
// seconds, on one site.
inline constexpr std::string_view kSupportSignInsTable = "support_sign_ins";
inline constexpr std::string_view kSupportSignInsId = "id";
// The SHA-256 (hex) of the token, never the token.
inline constexpr std::string_view kSupportSignInsTokenHash = "token_hash";
inline constexpr std::string_view kSupportSignInsTenantId = "tenant_id";
// The operator's id in the PLATFORM SITE's `people`: another database, so no
// foreign key. The name is kept as it was then.
inline constexpr std::string_view kSupportSignInsOperatorPersonId = "operator_person_id";
inline constexpr std::string_view kSupportSignInsOperatorName = "operator_name";
inline constexpr std::string_view kSupportSignInsReason = "reason";
inline constexpr std::string_view kSupportSignInsCreatedUs = "created_us";
inline constexpr std::string_view kSupportSignInsExpiresUs = "expires_us";
// When the token was presented, to its own site or another. NULL until then.
inline constexpr std::string_view kSupportSignInsUsedUs = "used_us";
// The SHA-256 (hex) of the client site's session it was swapped for, or NULL.
inline constexpr std::string_view kSupportSignInsSessionHash = "session_hash";

// What support did, for good: rows are added and never changed or removed, which
// the database itself refuses (SupportEventsAppendOnlySql).
inline constexpr std::string_view kSupportEventsTable = "support_events";
inline constexpr std::string_view kSupportEventsId = "id";
inline constexpr std::string_view kSupportEventsSignInId = "support_sign_in_id";
inline constexpr std::string_view kSupportEventsTenantId = "tenant_id";
inline constexpr std::string_view kSupportEventsOperatorPersonId = "operator_person_id";
inline constexpr std::string_view kSupportEventsOperatorName = "operator_name";
inline constexpr std::string_view kSupportEventsReason = "reason";
inline constexpr std::string_view kSupportEventsKind = "kind";
inline constexpr std::string_view kSupportEventsWhenUs = "when_us";
// On a `started` row, when the session ends by itself: a session with no `ended`
// row ended then.
inline constexpr std::string_view kSupportEventsUntilUs = "until_us";

inline constexpr std::string_view kSupportEventStarted = "started";
inline constexpr std::string_view kSupportEventEnded = "ended";
inline constexpr std::string_view kSupportEventsKindCheck = "support_events_kind_check";
// A session starts once and ends once.
inline constexpr std::string_view kSupportEventsOnce = "support_events_once";

void MakeSupportSignInsTable(DatabaseInfo databaseInfo);
void MakeSupportEventsTable(DatabaseInfo databaseInfo);

// The trigger that refuses to change or remove a `support_events` row.
// DatabaseInfo can't describe one, so whatever creates the table runs these, in
// order, after it. Safe to run again.
std::vector<std::string> SupportEventsAppendOnlySql();

}  // namespace DbSchema
