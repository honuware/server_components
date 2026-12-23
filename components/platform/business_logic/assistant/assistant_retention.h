#pragma once

#include <cstdint>

#include "business_logic/assistant/assistant_settings.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// How long a person's daily message counts are kept: past the longest month, so
// a monthly limit never loses a day it still counts, in any time zone.
inline constexpr int64_t kPersonUsageKeptDays = 62;

// How long a visitor's conversation is kept, unless the studio keeps everyone's
// for less.
inline constexpr int64_t kVisitorRetentionDays = 7;
// The days a visitor's conversations are kept under these settings.
int64_t VisitorRetentionDays(const AssistantSettings& settings);

// How long a visitor is known after pressing Got it: as long as their cookie
// lasts, and past the longest month, so a monthly limit doesn't start over in
// the middle of one.
inline constexpr int64_t kVisitorKeptDays = 62;

struct RetentionResult {
    int64_t conversationsDeleted = 0;  // their messages and actions went too
    int64_t snapshotsDeleted = 0;
    int64_t personUsageDeleted = 0;  // daily counts, one per person, day and tier
    // How many of conversationsDeleted were visitors'.
    int64_t visitorConversationsDeleted = 0;
    int64_t visitorsDeleted = 0;
    int64_t visitorUsageDeleted = 0;  // daily counts, one per day and browser or address
};

// Helpdesk Phase 2: the daily assistant_retention job. Deletes the
// conversations whose last message is older than the studio keeps them
// (assistant_retention_days, and at most kVisitorRetentionDays for a visitor's),
// the visitors whose cookies have run out, the prompt snapshots no conversation uses any
// more, and people's daily counts once no limit can need them. Keeps the monthly
// usage and who acknowledged the notice. Safe to run again.
RetentionResult RunAssistantRetention(
    Transaction& transaction, DatabaseHelper databaseHelper, const Secrets::SecretsHelper& secrets);

}  // namespace Assistant
