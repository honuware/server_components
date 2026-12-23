#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// A visitor where the assistant's code takes a person's id (their conversations,
// their limits, AssistantPerson::id): the negative of their row's id, which can
// never be a person's.
inline constexpr int64_t AskerIdOfVisitor(int64_t visitorId) { return -visitorId; }
inline constexpr bool IsVisitorAsker(int64_t askerId) { return askerId < 0; }
inline constexpr int64_t VisitorIdOfAsker(int64_t askerId) { return -askerId; }

// Helpdesk Phase 12: the signed-out visitors who have read the notice
// (db_schema/assistant_tables.h). Deleting one deletes their conversations.
class AssistantVisitors {
public:
    explicit AssistantVisitors(DatabaseHelper databaseHelper);
    AssistantVisitors(const AssistantVisitors&) = default;
    AssistantVisitors& operator=(const AssistantVisitors&) = default;
    ~AssistantVisitors() = default;

    // They pressed Got it on this version of the notice, now: a new visitor, or
    // the one with that key again. Returns their id.
    int64_t Acknowledge(
        Transaction& transaction, std::string_view visitorKey, std::string_view addressKey,
        int noticeVersion);

    KeyValueTable GetVisitor(Transaction& transaction, int64_t id) const;
    KeyValueTable GetVisitorByKey(Transaction& transaction, std::string_view visitorKey) const;

    // Where they are now.
    void SetAddress(Transaction& transaction, int64_t id, std::string_view addressKey);

    // How many visitors were new at this address since sinceUs.
    int64_t CountNewSince(
        Transaction& transaction, std::string_view addressKey, int64_t sinceUs) const;

    // Deletes everyone who last pressed Got it before beforeUs. Returns how many.
    int64_t DeleteAcknowledgedBefore(Transaction& transaction, int64_t beforeUs);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
