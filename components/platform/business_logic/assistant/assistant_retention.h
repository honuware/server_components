#pragma once

#include <cstdint>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// How long a person's daily message counts are kept: past the longest month, so
// a monthly limit never loses a day it still counts, in any time zone.
inline constexpr int64_t kPersonUsageKeptDays = 62;

struct RetentionResult {
    int64_t conversationsDeleted = 0;  // their messages and actions went too
    int64_t snapshotsDeleted = 0;
    int64_t personUsageDeleted = 0;  // daily counts, one per person, day and tier
};

// Helpdesk Phase 2: the daily assistant_retention job. Deletes the
// conversations whose last message is older than the studio keeps them
// (assistant_retention_days), the prompt snapshots no conversation uses any
// more, and people's daily counts once no limit can need them. Keeps the monthly
// usage and who acknowledged the notice. Safe to run again.
RetentionResult RunAssistantRetention(
    Transaction& transaction, DatabaseHelper databaseHelper, const Secrets::SecretsHelper& secrets);

}  // namespace Assistant
