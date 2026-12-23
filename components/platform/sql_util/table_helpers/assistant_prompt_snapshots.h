#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 2: the tools and system text conversations started with, one
// row per pair of hashes (db_schema/assistant_tables.h).
class AssistantPromptSnapshots {
public:
    explicit AssistantPromptSnapshots(DatabaseHelper databaseHelper);
    AssistantPromptSnapshots(const AssistantPromptSnapshots&) = default;
    AssistantPromptSnapshots& operator=(const AssistantPromptSnapshots&) = default;
    ~AssistantPromptSnapshots() = default;

    // Stores the snapshot, or marks the one already stored as used now. Call it
    // in the transaction that adds the conversation: the mark is what keeps
    // DeleteUnused from taking it in between.
    void SaveSnapshot(
        Transaction& transaction,
        std::string_view toolsHash,
        std::string_view systemHash,
        std::string_view toolsJson,
        std::string_view systemJson);

    // Empty when there is none.
    KeyValueTable GetSnapshot(
        Transaction& transaction, std::string_view toolsHash, std::string_view systemHash) const;

    // Deletes every snapshot no conversation uses and none has started with
    // since lastUsedBeforeUs. Returns how many.
    int64_t DeleteUnused(Transaction& transaction, int64_t lastUsedBeforeUs);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
