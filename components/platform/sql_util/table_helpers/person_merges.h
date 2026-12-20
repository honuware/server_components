#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// VAMP parity Phase 12: typed SQL over the person_merges table, the audit of
// one person merged into another. Business_logic's PersonMergeHelper is its
// caller and holds the rules.
class PersonMerges {
public:
    explicit PersonMerges(DatabaseHelper databaseHelper);
    PersonMerges(const PersonMerges&) = default;
    PersonMerges& operator=(const PersonMerges&) = default;
    ~PersonMerges() = default;

    // Adds the record and returns its id. `mergedByPersonId` is empty when no
    // signed-in person asked for the merge.
    int64_t AddMerge(
        Transaction& transaction,
        int64_t keptPersonId,
        int64_t duplicatePersonId,
        std::string_view duplicateEmail,
        std::string_view duplicateFirstName,
        std::string_view duplicateLastName,
        std::optional<int64_t> mergedByPersonId,
        std::string_view countsJson);

    // The record of this person having been merged away, or an empty table
    // when they weren't.
    KeyValueTable GetMergeOfDuplicate(
        Transaction& transaction, int64_t duplicatePersonId) const;

    // Every merge that kept this person, oldest first.
    KeyValueTableArray GetMergesIntoKept(
        Transaction& transaction, int64_t keptPersonId) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
