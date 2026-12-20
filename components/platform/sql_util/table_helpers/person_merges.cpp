#include "person_merges.h"

#include <string>

#include "db_schema/person_merges.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAddMerge =
    "INSERT INTO person_merges (kept_person_id, duplicate_person_id, duplicate_email, "
    "duplicate_first_name, duplicate_last_name, merged_by_person_id, counts_json) "
    "VALUES ($1, $2, $3, $4, $5, $6, $7) RETURNING id";

// The same statement with a NULL for the person who asked, since a parameter
// can't carry one.
constexpr std::string_view kSqlAddMergeWithoutMerger =
    "INSERT INTO person_merges (kept_person_id, duplicate_person_id, duplicate_email, "
    "duplicate_first_name, duplicate_last_name, counts_json) "
    "VALUES ($1, $2, $3, $4, $5, $6) RETURNING id";

constexpr std::string_view kSqlGetMergeOfDuplicate =
    "SELECT * FROM person_merges WHERE duplicate_person_id = $1";

constexpr std::string_view kSqlGetMergesIntoKept =
    "SELECT * FROM person_merges WHERE kept_person_id = $1 ORDER BY id ASC";

}  // namespace

PersonMerges::PersonMerges(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

int64_t PersonMerges::AddMerge(
    Transaction& transaction,
    int64_t keptPersonId,
    int64_t duplicatePersonId,
    std::string_view duplicateEmail,
    std::string_view duplicateFirstName,
    std::string_view duplicateLastName,
    std::optional<int64_t> mergedByPersonId,
    std::string_view countsJson) {
    std::string id;
    if (mergedByPersonId.has_value()) {
        id = transaction.RunSqlStatementReturningOneValue(
            std::string(kSqlAddMerge),
            StringFromInt(keptPersonId), StringFromInt(duplicatePersonId),
            std::string(duplicateEmail), std::string(duplicateFirstName),
            std::string(duplicateLastName), StringFromInt(*mergedByPersonId),
            std::string(countsJson));
    } else {
        id = transaction.RunSqlStatementReturningOneValue(
            std::string(kSqlAddMergeWithoutMerger),
            StringFromInt(keptPersonId), StringFromInt(duplicatePersonId),
            std::string(duplicateEmail), std::string(duplicateFirstName),
            std::string(duplicateLastName), std::string(countsJson));
    }
    return std::stoll(id);
}

KeyValueTable PersonMerges::GetMergeOfDuplicate(
    Transaction& transaction, int64_t duplicatePersonId) const {
    KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSqlGetMergeOfDuplicate), StringFromInt(duplicatePersonId));
    return rows.empty() ? KeyValueTable{} : rows.front();
}

KeyValueTableArray PersonMerges::GetMergesIntoKept(
    Transaction& transaction, int64_t keptPersonId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSqlGetMergesIntoKept), StringFromInt(keptPersonId));
}

}  // namespace TableHelpers
