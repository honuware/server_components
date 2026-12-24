#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/person_merge/person_merge_rules.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace PersonMerge {

// Why a merge can't go ahead.
enum class MergeProblem {
    None,
    // The same account was named twice.
    SameAccount,
    KeptPersonNotFound,
    DuplicatePersonNotFound,
    // An account that was already merged away can't be the one kept, or be
    // merged again.
    KeptPersonAlreadyMerged,
    DuplicatePersonAlreadyMerged,
    // Either account is one the system signs in as (the rules' refused email
    // domain), which can't be merged or merged into.
    SystemAccount,
    // The account to keep is a person without a sign-in and the duplicate can
    // sign in: merging that way would lock the person out.
    KeptAccountCannotSignIn,
    // A table with a person foreign key that the default move can't handle and
    // no rule covers. Nothing is changed.
    TableNeedsARule,
};

// What happens, or happened, to one table's rows that point at the duplicate.
struct TableChange {
    std::string tableName;
    std::string columnName;
    RowAction action = RowAction::Move;
    // Rows that now point at the kept account.
    int64_t moved = 0;
    // Rows deleted: by a Delete rule, or because they linked the two accounts
    // to each other (MoveRowsDroppingSelfLinks), counted under the first of the
    // pair's columns. A deleted row is counted here only.
    int64_t deleted = 0;
    // Rows of the duplicate's that the kept account already had a copy of, so
    // the kept account's copy stays and these are removed (after their number
    // is added to it, by a rule that adds up).
    int64_t droppedAsDuplicate = 0;
    // Moved rows whose flag (such as "default card") was set false because the
    // kept account has one.
    int64_t flagsCleared = 0;

    int64_t Affected() const { return moved + deleted + droppedAsDuplicate; }
};

struct MergeResult {
    MergeProblem problem = MergeProblem::None;
    // Says what is wrong when `problem` isn't None.
    std::string message;
    // The person_merges row. Set by Merge on success; 0 for a preview.
    int64_t mergeId = 0;
    // The two accounts, as they were: set whenever they were found.
    std::string keptEmail;
    std::string keptFirstName;
    std::string keptLastName;
    std::string duplicateEmail;
    std::string duplicateFirstName;
    std::string duplicateLastName;
    // One entry for each table column that points at a person and has rows for
    // the duplicate; the tables with none are left out.
    std::vector<TableChange> tables;

    bool Ok() const { return problem == MergeProblem::None; }
    int64_t TotalMoved() const;
    int64_t TotalDeleted() const;
    int64_t TotalDroppedAsDuplicate() const;
};

// One table column that points at people.id, and whether a merge can handle it.
struct PersonColumn {
    std::string tableName;
    std::string columnName;
    bool hasRule = false;
    // Empty when the merge can handle the column. Otherwise says why it can't:
    // the table needs a rule.
    std::string problem;

    bool Covered() const { return problem.empty(); }
};

// Merges one person into another (VAMP parity Phase 12).
//
// Every table that points at people.id is found from the database's own
// foreign keys, so a table added later is covered without anyone remembering
// to: it takes the default (its rows move to the kept account) unless the
// PersonMergeRules say otherwise. Everything happens in the caller's
// transaction, so a merge that stops partway leaves nothing changed.
class PersonMergeHelper {
public:
    PersonMergeHelper(DatabaseHelper databaseHelper, PersonMergeRules rules);
    PersonMergeHelper(const PersonMergeHelper&) = default;
    PersonMergeHelper& operator=(const PersonMergeHelper&) = default;
    ~PersonMergeHelper() = default;

    // What Merge would do, changing nothing.
    MergeResult Preview(
        Transaction& transaction, int64_t keptPersonId, int64_t duplicatePersonId);

    // Moves (or deletes, by the rules) every row that points at the duplicate,
    // deactivates the duplicate's account (its email becomes
    // merged-<id>@merged.invalid, its password can't match, and it is no longer
    // verified), runs the rules' after-merge steps before that, and records the merge. `mergedByPersonId` is who asked, empty for
    // a script. When the result has a problem, nothing was changed.
    MergeResult Merge(
        Transaction& transaction,
        int64_t keptPersonId,
        int64_t duplicatePersonId,
        std::optional<int64_t> mergedByPersonId);

    // Every column that points at people.id, in table order, with whether a
    // merge can handle it. An application's test fails on any that isn't
    // Covered(), so a new table can't be forgotten.
    std::vector<PersonColumn> ListPersonColumns(Transaction& transaction) const;

    // The names of tables that have a rule but no column pointing at a person:
    // a rule for a table that was renamed or dropped.
    std::vector<std::string> ListRulesWithoutATable(Transaction& transaction) const;

    const PersonMergeRules& Rules() const { return rules_; }

private:
    MergeResult Plan(Transaction& transaction, int64_t keptPersonId, int64_t duplicatePersonId, bool apply);

    DatabaseHelper databaseHelper_;
    PersonMergeRules rules_;
};

// The text stored in person_merges.counts_json for a result.
std::string CountsJson(const MergeResult& result);

// What the duplicate's email address becomes.
std::string MergedAwayEmail(int64_t duplicatePersonId);

}  // namespace PersonMerge
