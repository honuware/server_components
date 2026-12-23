#pragma once

#include <cstdint>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 2: who pressed Got it on which version of the assistant's
// first-open notice (db_schema/assistant_tables.h).
class AssistantNoticeAcknowledgements {
public:
    explicit AssistantNoticeAcknowledgements(DatabaseHelper databaseHelper);
    AssistantNoticeAcknowledgements(const AssistantNoticeAcknowledgements&) = default;
    AssistantNoticeAcknowledgements& operator=(const AssistantNoticeAcknowledgements&) = default;
    ~AssistantNoticeAcknowledgements() = default;

    // Records it, as of now. Pressing again (or twice at once) keeps the first
    // time.
    void Acknowledge(Transaction& transaction, int64_t personId, int noticeVersion);

    bool HasAcknowledged(Transaction& transaction, int64_t personId, int noticeVersion) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
