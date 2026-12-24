#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Transaction;

namespace PersonMerge {

// What to do with one table's rows that belong to the account being merged
// away. A table with no rule gets the default: its rows move to the account
// being kept.
enum class RowAction {
    // The rows now belong to the kept account. Where the kept account already
    // has the same row (a unique constraint on the person and something else,
    // or on the person alone), the kept account's copy stays and the
    // duplicate's is dropped.
    Move,
    // The rows are deleted. For what means nothing once the account is gone,
    // such as its sign-in sessions.
    Delete,
};

struct TableRule {
    RowAction action = RowAction::Move;
    // Move only. A yes/no column of which at most one row per person should be
    // true, such as a default card. When the kept account has a row with it
    // true, the moved rows are set false, so the kept account's choice stays.
    std::string keepKeptFlagColumn;
    // The column that says whose row it is, for the flag above. A table can
    // have other columns that point at a person (who added the card, who
    // refunded the purchase); the flag is only looked at and cleared through
    // this one.
    std::string flagOwnerColumn = "person_id";
    // Move only. A whole-number column, such as a day's count. Where the kept
    // account already has the same row, the duplicate's number is added to the
    // kept account's before the duplicate's copy is dropped.
    std::string addedColumn;
    // Move only. Two columns of a table that links one person to another, such
    // as a guardian and their dependent. A row that would end with the kept
    // account in both is deleted. Both empty when the table has no such pair.
    std::pair<std::string, std::string> selfLinkColumns;
};

// Something an application does once a merge's rows have moved.
using AfterMergeStep = std::function<
    void(Transaction& transaction, int64_t keptPersonId, int64_t duplicatePersonId)>;

// The rules for a database's tables, by table name. A framework table's rule is
// here already (Framework()); an application adds its own for the tables it
// owns. A rule applies to every column of the table that points at a person, except
// that a flag is kept through its owner column alone.
class PersonMergeRules {
public:
    // The framework's own tables that point at a person: sign-in state is
    // deleted (the duplicate's sessions, remembered devices, pending tokens and
    // linked Google and Microsoft sign-ins), and so are its conversations with
    // the assistant; role assignments move, and so do its daily message counts,
    // added to the kept account's.
    static PersonMergeRules Framework();

    // Each returns this, so an application can chain its rules.
    PersonMergeRules& MoveRows(std::string_view tableName);
    PersonMergeRules& DeleteRows(std::string_view tableName);
    PersonMergeRules& MoveRowsKeepingKeptFlag(
        std::string_view tableName,
        std::string_view flagColumn,
        std::string_view ownerColumn = "person_id");
    // The table may have only one unique index on its person column, a plain
    // one: it says which two rows are added together.
    PersonMergeRules& MoveRowsAddingUp(std::string_view tableName, std::string_view addedColumn);

    // Rows move as usual, except that one linking the two accounts to each
    // other, which would end up linking the kept account to itself, is deleted.
    // Only these two columns are compared, so the table may have other columns
    // that point at a person (who sent the invitation, say).
    PersonMergeRules& MoveRowsDroppingSelfLinks(
        std::string_view tableName,
        std::string_view firstColumn,
        std::string_view secondColumn);

    // Runs on Merge, in its transaction, once every row has moved and before
    // the duplicate is deactivated. Preview doesn't run it, and nothing it
    // changes is in the merge's counts. More than one runs in the order added.
    PersonMergeRules& AfterMerge(AfterMergeStep step);
    const std::vector<AfterMergeStep>& AfterMergeSteps() const { return afterMergeSteps_; }

    // Accounts whose email ends with this domain (the ones the system itself
    // signs in as, such as the scheduler) are refused as either side of a merge:
    // merging one away would lock the system out. The application says which
    // domain; empty (the default) refuses none.
    PersonMergeRules& RefuseAccountsWithEmailDomain(std::string_view domain);
    const std::string& RefusedEmailDomain() const { return refusedEmailDomain_; }

    // Refuse a merge whose duplicate is the account the admin is signed in as:
    // merging it away deletes their own session and moves their roles, leaving
    // them locked out. The endpoints check this, so an application opts in.
    PersonMergeRules& RefuseTheSignedInAccountAsDuplicate();
    bool RefusesTheSignedInAccountAsDuplicate() const { return refuseSignedInAccount_; }

    // Adds every rule of `other`, replacing a rule for the same table, and its
    // refused email domain and signed-in-account refusal when it has them. Its
    // after-merge steps run after the ones already here.
    PersonMergeRules& Add(const PersonMergeRules& other);

    bool HasRule(std::string_view tableName) const;
    // The table's rule, or a plain Move when it has none.
    TableRule RuleFor(std::string_view tableName) const;
    const std::map<std::string, TableRule, std::less<>>& Rules() const { return rules_; }

private:
    std::map<std::string, TableRule, std::less<>> rules_;
    std::string refusedEmailDomain_;
    bool refuseSignedInAccount_ = false;
    std::vector<AfterMergeStep> afterMergeSteps_;
};

}  // namespace PersonMerge
