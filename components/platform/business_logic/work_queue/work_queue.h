#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Work {

// H14 (CommunityFinder EV6, its OQ10): a small work queue -- "a poor man's
// message queue" -- for a job that must not hold a transaction while it waits
// on the network. Each piece of work is one row in work_items:
//
//   1. Start, in a short transaction: claims the key and stores a copy of the
//      inputs, a sequence id and a deadline. Commit.
//   2. The slow part, with no transaction open, working from that copy.
//   3. Finish, in a new short transaction that also holds the results: true
//      only while the item is still this run's, so a run that was cancelled,
//      timed out or taken over writes nothing. Commit.
//
// A crashed or hung run leaves its item behind. The next Start on its key takes
// it over once it's past its deadline, and DeleteExpired (run by a cleanup job)
// removes the rest. Every time comparison uses the database's clock.

struct WorkItem {
    int64_t id = 0;
    std::string kind;
    std::string itemKey;
    std::string payload;
    int64_t sequenceId = 0;
    std::string status;  // DbSchema::kWorkItemsStatusRunning or ...Cancelled
    int64_t createdUs = 0;
    int64_t deadlineUs = 0;
};

class WorkQueue {
public:
    explicit WorkQueue(DatabaseHelper databaseHelper);

    // Claims (kind, itemKey) for a run that must finish within timeoutUs, and
    // returns the item to finish it with. Returns nullopt when the key already
    // has a live item: one inside its deadline that isn't cancelled (it's
    // already running). An item past its deadline, or cancelled, is taken over:
    // this run gets it with a new sequence id, so the old run's Finish fails.
    // Throws std::invalid_argument for an empty kind or key, or a timeout that
    // isn't positive.
    std::optional<WorkItem> Start(Transaction& transaction, std::string_view kind,
                                  std::string_view itemKey, std::string_view payload,
                                  int64_t timeoutUs);

    // True when the item is still there with this sequence id, running and
    // inside its deadline: then it is deleted in `transaction`, so the caller's
    // writes and the removal commit together. False otherwise, and the caller
    // must not write its results.
    bool Finish(Transaction& transaction, int64_t id, int64_t sequenceId);

    // Marks the item cancelled, so its run's Finish fails and it writes
    // nothing. The next Start on its key takes it over. False when there is no
    // such item.
    bool Cancel(Transaction& transaction, int64_t id);

    // Removes every item whose deadline is before nowUs, for the cleanup job.
    // Returns how many.
    int64_t DeleteExpired(Transaction& transaction, int64_t nowUs);

    // The items of one kind, oldest first.
    std::vector<WorkItem> List(Transaction& transaction, std::string_view kind);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Work
