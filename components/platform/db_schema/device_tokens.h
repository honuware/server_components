#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

    inline constexpr std::string_view kDeviceTokensTable = "device_tokens";
    inline constexpr std::string_view kDeviceTokensId = "id";
    inline constexpr std::string_view kDeviceTokensUuid = "uuid";
    inline constexpr std::string_view kDeviceTokensPersonId = "person_id";
    inline constexpr std::string_view kDeviceTokensSecretHash = "secret_hash";
    inline constexpr std::string_view kDeviceTokensCreatedAt = "created_at";
    inline constexpr std::string_view kDeviceTokensLastUsedAt = "last_used_at";
    inline constexpr std::string_view kDeviceTokensExpiresAt = "expires_at";
    inline constexpr std::string_view kDeviceTokensRevoked = "revoked";
    // Beta feedback 11.3 — two tabs restoring a sign-in at once: the slower
    // one presents the token the faster one just rotated. The hash it had and
    // until when it's still accepted (honuware migration 0005).
    inline constexpr std::string_view kDeviceTokensPreviousSecretHash = "previous_secret_hash";
    inline constexpr std::string_view kDeviceTokensPreviousValidUntil = "previous_valid_until";

    void MakeDeviceTokensTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema