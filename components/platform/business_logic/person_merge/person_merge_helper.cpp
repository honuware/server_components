#include "business_logic/person_merge/person_merge_helper.h"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

#include "business_logic/auth/service_account.h"
#include "db_schema/people.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_merges.h"
#include "util/json_value.h"
#include "util/types.h"

namespace PersonMerge {

namespace {

// Table and column names come from the database's own catalog, but they are
// quoted all the same: a name with a capital or a space is still one name.
std::string Quote(std::string_view identifier) {
    std::string quoted = "\"";
    for (char character : identifier) {
        if (character == '"') {
            quoted += '"';
        }
        quoted += character;
    }
    quoted += '"';
    return quoted;
}

int64_t Count(Transaction& transaction, const std::string& sql, const StringArray& params) {
    // The helper takes its parameters as a pack, so the two lengths this file
    // uses are spelled out.
    switch (params.size()) {
        case 1:
            return std::stoll(transaction.RunSqlStatementReturningOneValue(sql, params[0]));
        case 2:
            return std::stoll(transaction.RunSqlStatementReturningOneValue(sql, params[0], params[1]));
        default:
            throw std::logic_error("Count takes one or two parameters");
    }
}

bool Contains(const StringArray& columns, std::string_view column) {
    return std::find(columns.begin(), columns.end(), column) != columns.end();
}

// The unique indexes that include this column.
std::vector<DbMeta::UniqueIndexInfo> IndexesWithColumn(
    const std::vector<DbMeta::UniqueIndexInfo>& indexes, std::string_view column) {
    std::vector<DbMeta::UniqueIndexInfo> result;
    for (const DbMeta::UniqueIndexInfo& index : indexes) {
        if (Contains(index.columns, column)) {
            result.push_back(index);
        }
    }
    return result;
}

// True for a row (whose columns are named bare) that links the two accounts, or
// either to itself, through the rule's two columns: moved, it would link the
// kept account to itself. "FALSE" for a table with no such rule. The ids are
// written in, not passed: a query can't be given a parameter it never names, and
// most of the queries this goes into don't name both.
std::string SelfLinkPredicate(
    const TableRule& rule, int64_t keptPersonId, int64_t duplicatePersonId) {
    const auto& [first, second] = rule.selfLinkColumns;
    if (first.empty()) {
        return "FALSE";
    }
    const std::string either =
        " IN (" + std::to_string(keptPersonId) + ", " + std::to_string(duplicatePersonId) + ")";
    // An empty column makes the comparison NULL, which is not a self-link.
    return "((" + Quote(first) + either + " AND " + Quote(second) + either + ") IS TRUE)";
}

// Says why the default move can't be trusted for this column, or "" when it can.
// A unique index with a WHERE clause or an expression holds only for some rows
// or for something other than the columns, so two rows with equal columns may
// or may not clash and the merge can't tell which to drop.
std::string ColumnProblem(
    const PersonMergeRules& rules,
    std::string_view tableName,
    std::string_view columnName,
    const std::vector<DbMeta::UniqueIndexInfo>& indexes) {
    if (rules.HasRule(tableName)) {
        const std::string added = rules.RuleFor(tableName).addedColumn;
        const std::vector<DbMeta::UniqueIndexInfo> onColumn = IndexesWithColumn(indexes, columnName);
        if (!added.empty() && (onColumn.size() > 1 || (onColumn.size() == 1 && !onColumn[0].plain))) {
            return "Table " + std::string(tableName) + " adds up " + added +
                ", which needs a single plain unique index on " + std::string(columnName) +
                ": fix its rule";
        }
        return {};
    }
    for (const DbMeta::UniqueIndexInfo& index : IndexesWithColumn(indexes, columnName)) {
        if (!index.plain) {
            return "Table " + std::string(tableName) + " has a unique index on " +
                std::string(columnName) +
                " with a condition or an expression, so its rows can't be moved by default: "
                "give it a rule";
        }
    }
    return {};
}

// True for a duplicate's row (aliased d) that the kept account already has a
// copy of: some unique index made of the person column and others, where the
// kept account has a row equal in all the others. $1 is the kept account.
//
// An index with a WHERE clause holds only among the rows that satisfy it, so
// both rows must: the clause is written bare for d, where the column names
// belong to the outer table, and again inside the subquery, where the same
// bare names belong to k. An index with an expression among its keys can't be
// put in terms of its columns and is left out.
//
// clearedFlag names a boolean column the merge sets to false on the duplicate's
// rows (the kept account has the flag) after the clashing ones are dropped. The
// clash is judged on the row as it will be then: d is read through a copy of the
// row with that column false, so an index that reads the flag (WHERE is_default)
// doesn't make the duplicate's flagged row a copy of the kept account's.
//
// selfLink (SelfLinkPredicate) leaves out the kept account's rows that the merge
// deletes: a row that will be gone is no copy.
std::string ConflictPredicate(
    std::string_view tableName,
    std::string_view columnName,
    const std::vector<DbMeta::UniqueIndexInfo>& indexes,
    const std::string& selfLink,
    std::string_view clearedFlag) {
    const std::string row = clearedFlag.empty() ? "d" : "dc";
    std::string predicate;
    for (const DbMeta::UniqueIndexInfo& index : IndexesWithColumn(indexes, columnName)) {
        if (index.hasExpression) {
            continue;
        }
        std::string exists = "EXISTS (SELECT 1 FROM " + Quote(tableName) + " AS k WHERE k." +
            Quote(columnName) + " = $1::bigint AND NOT " + selfLink;
        for (const std::string& other : index.columns) {
            if (other != columnName) {
                exists += " AND k." + Quote(other) + " = " + row + "." + Quote(other);
            }
        }
        if (!index.predicate.empty()) {
            exists += " AND (" + index.predicate + ")";
        }
        exists += ")";
        if (!index.predicate.empty()) {
            exists = "((" + index.predicate + ") AND " + exists + ")";
        }
        if (!clearedFlag.empty()) {
            std::string key(clearedFlag);
            for (std::size_t at = key.find('\''); at != std::string::npos; at = key.find('\'', at + 2)) {
                key.insert(at, "'");
            }
            exists = "(SELECT " + exists + " FROM jsonb_populate_record(d, jsonb_build_object('" +
                key + "', false)) AS dc)";
        }
        predicate += (predicate.empty() ? "" : " OR ") + exists;
    }
    return predicate;
}

// Adds each of the duplicate's rows to the kept account's row that clashes with
// it under `index`. $1 is the kept account, $2 the duplicate.
std::string AddUpStatement(
    std::string_view tableName,
    std::string_view columnName,
    std::string_view addedColumn,
    const DbMeta::UniqueIndexInfo& index) {
    const std::string table = Quote(tableName);
    const std::string person = Quote(columnName);
    const std::string added = Quote(addedColumn);
    std::string sql = "UPDATE " + table + " AS k SET " + added + " = k." + added + " + d." + added +
        " FROM " + table + " AS d WHERE k." + person + " = $1::bigint AND d." + person + " = $2::bigint";
    for (const std::string& other : index.columns) {
        if (other != columnName) {
            sql += " AND k." + Quote(other) + " = d." + Quote(other);
        }
    }
    return sql;
}

}  // namespace

int64_t MergeResult::TotalMoved() const {
    int64_t total = 0;
    for (const TableChange& change : tables) total += change.moved;
    return total;
}

int64_t MergeResult::TotalDeleted() const {
    int64_t total = 0;
    for (const TableChange& change : tables) total += change.deleted;
    return total;
}

int64_t MergeResult::TotalDroppedAsDuplicate() const {
    int64_t total = 0;
    for (const TableChange& change : tables) total += change.droppedAsDuplicate;
    return total;
}

std::string MergedAwayEmail(int64_t duplicatePersonId) {
    return "merged-" + std::to_string(duplicatePersonId) + "@merged.invalid";
}

std::string CountsJson(const MergeResult& result) {
    Json::JsonArray tables;
    for (const TableChange& change : result.tables) {
        tables.push_back(Json::Value(Json::JsonObject{
            {"table", Json::Value(change.tableName)},
            {"column", Json::Value(change.columnName)},
            {"action", Json::Value(std::string(
                change.action == RowAction::Delete ? "delete" : "move"))},
            {"moved", Json::Value(change.moved)},
            {"deleted", Json::Value(change.deleted)},
            {"dropped_as_duplicate", Json::Value(change.droppedAsDuplicate)},
            {"flags_cleared", Json::Value(change.flagsCleared)},
        }));
    }
    return Json::Value(Json::JsonObject{
        {"tables", Json::Value(tables)},
        {"moved", Json::Value(result.TotalMoved())},
        {"deleted", Json::Value(result.TotalDeleted())},
        {"dropped_as_duplicate", Json::Value(result.TotalDroppedAsDuplicate())},
    }).ToString();
}

PersonMergeHelper::PersonMergeHelper(DatabaseHelper databaseHelper, PersonMergeRules rules)
    : databaseHelper_(databaseHelper), rules_(std::move(rules)) {}

std::vector<PersonColumn> PersonMergeHelper::ListPersonColumns(Transaction& transaction) const {
    std::vector<PersonColumn> result;
    std::map<std::string, std::vector<DbMeta::UniqueIndexInfo>> indexesByTable;
    for (const DbMeta::ForeignKeyColumn& column : DbMeta::ListForeignKeyColumnsReferencing(
             transaction, DbSchema::kPeopleTable, DbSchema::kPeopleId)) {
        auto indexes = indexesByTable.find(column.tableName);
        if (indexes == indexesByTable.end()) {
            indexes = indexesByTable.emplace(
                column.tableName, DbMeta::ListUniqueIndexes(transaction, column.tableName)).first;
        }
        PersonColumn personColumn;
        personColumn.tableName = column.tableName;
        personColumn.columnName = column.columnName;
        personColumn.hasRule = rules_.HasRule(column.tableName);
        personColumn.problem =
            ColumnProblem(rules_, column.tableName, column.columnName, indexes->second);
        result.push_back(std::move(personColumn));
    }
    // A flag rule whose owner column isn't one of the table's person columns
    // would never be applied, and the kept account's default would be lost
    // without a word: the table needs its rule fixed.
    for (PersonColumn& personColumn : result) {
        const TableRule rule = rules_.RuleFor(personColumn.tableName);
        if (!personColumn.problem.empty() || rule.keepKeptFlagColumn.empty()) {
            continue;
        }
        const bool ownerIsAPersonColumn = std::any_of(
            result.begin(), result.end(), [&](const PersonColumn& other) {
                return other.tableName == personColumn.tableName &&
                    other.columnName == rule.flagOwnerColumn;
            });
        if (!ownerIsAPersonColumn) {
            personColumn.problem = "Table " + personColumn.tableName + " keeps the flag " +
                rule.keepKeptFlagColumn + " by " + rule.flagOwnerColumn +
                ", which is not a column of it that points at a person: fix its rule";
        }
    }
    // The same for a self-link rule: named wrong, it would drop nothing, or
    // fail halfway.
    for (PersonColumn& personColumn : result) {
        const auto [first, second] = rules_.RuleFor(personColumn.tableName).selfLinkColumns;
        if (!personColumn.problem.empty() || (first.empty() && second.empty())) {
            continue;
        }
        auto isAPersonColumn = [&](const std::string& columnName) {
            return std::any_of(result.begin(), result.end(), [&](const PersonColumn& other) {
                return other.tableName == personColumn.tableName && other.columnName == columnName;
            });
        };
        if (first == second || !isAPersonColumn(first) || !isAPersonColumn(second)) {
            personColumn.problem = "Table " + personColumn.tableName + " drops self-links by " +
                first + " and " + second +
                ", which are not two columns of it that point at a person: fix its rule";
        }
    }
    return result;
}

std::vector<std::string> PersonMergeHelper::ListRulesWithoutATable(Transaction& transaction) const {
    std::set<std::string> tablesWithAPersonColumn;
    for (const PersonColumn& column : ListPersonColumns(transaction)) {
        tablesWithAPersonColumn.insert(column.tableName);
    }
    std::vector<std::string> result;
    for (const auto& entry : rules_.Rules()) {
        if (tablesWithAPersonColumn.count(entry.first) == 0) {
            result.push_back(entry.first);
        }
    }
    return result;
}

MergeResult PersonMergeHelper::Preview(
    Transaction& transaction, int64_t keptPersonId, int64_t duplicatePersonId) {
    return Plan(transaction, keptPersonId, duplicatePersonId, /*apply=*/false);
}

MergeResult PersonMergeHelper::Merge(
    Transaction& transaction,
    int64_t keptPersonId,
    int64_t duplicatePersonId,
    std::optional<int64_t> mergedByPersonId) {
    MergeResult result = Plan(transaction, keptPersonId, duplicatePersonId, /*apply=*/true);
    if (!result.Ok()) {
        return result;
    }
    for (const AfterMergeStep& step : rules_.AfterMergeSteps()) {
        step(transaction, keptPersonId, duplicatePersonId);
    }
    TableHelpers::People(databaseHelper_).Deactivate(
        transaction, duplicatePersonId, MergedAwayEmail(duplicatePersonId));
    result.mergeId = TableHelpers::PersonMerges(databaseHelper_).AddMerge(
        transaction, keptPersonId, duplicatePersonId, result.duplicateEmail,
        result.duplicateFirstName, result.duplicateLastName, mergedByPersonId,
        CountsJson(result));
    return result;
}

MergeResult PersonMergeHelper::Plan(
    Transaction& transaction, int64_t keptPersonId, int64_t duplicatePersonId, bool apply) {
    MergeResult result;
    auto refuse = [&](MergeProblem problem, std::string message) {
        result.problem = problem;
        result.message = std::move(message);
        return result;
    };

    if (keptPersonId == duplicatePersonId) {
        return refuse(MergeProblem::SameAccount, "Pick two different accounts to merge");
    }

    const std::string kept = StringFromInt(keptPersonId);
    const std::string duplicate = StringFromInt(duplicatePersonId);
    if (apply) {
        // Both rows, in id order whichever way round they were named, so two
        // merges that name the same pair can't wait on each other.
        transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT id FROM people WHERE id = $1::bigint OR id = $2::bigint ORDER BY id FOR UPDATE",
            kept, duplicate);
    }

    TableHelpers::People people(databaseHelper_);
    TableHelpers::PersonMerges merges(databaseHelper_);
    KeyValueTable keptRow = people.GetPersonById(transaction, keptPersonId);
    KeyValueTable duplicateRow = people.GetPersonById(transaction, duplicatePersonId);
    if (keptRow.empty()) {
        return refuse(MergeProblem::KeptPersonNotFound, "The account to keep doesn't exist");
    }
    if (duplicateRow.empty()) {
        return refuse(MergeProblem::DuplicatePersonNotFound, "The account to merge away doesn't exist");
    }
    result.keptEmail = keptRow.at(std::string(DbSchema::kPeopleEmail));
    result.keptFirstName = keptRow.at(std::string(DbSchema::kPeopleFirstName));
    result.keptLastName = keptRow.at(std::string(DbSchema::kPeopleLastName));
    result.duplicateEmail = duplicateRow.at(std::string(DbSchema::kPeopleEmail));
    result.duplicateFirstName = duplicateRow.at(std::string(DbSchema::kPeopleFirstName));
    result.duplicateLastName = duplicateRow.at(std::string(DbSchema::kPeopleLastName));
    const std::string& systemDomain = rules_.RefusedEmailDomain();
    const auto isSystemAccount = [&](const std::string& email) {
        return TableHelpers::IsSupportPersonEmail(email) ||
            (!systemDomain.empty() && Auth::IsServiceAccountEmail(email, systemDomain));
    };
    if (isSystemAccount(result.keptEmail) || isSystemAccount(result.duplicateEmail)) {
        return refuse(MergeProblem::SystemAccount,
                      "An account the system signs in as can't be merged");
    }
    if (!merges.GetMergeOfDuplicate(transaction, keptPersonId).empty()) {
        return refuse(MergeProblem::KeptPersonAlreadyMerged,
                      "The account to keep was itself merged into another account");
    }
    if (!merges.GetMergeOfDuplicate(transaction, duplicatePersonId).empty()) {
        return refuse(MergeProblem::DuplicatePersonAlreadyMerged,
                      "The account to merge away was already merged into another account");
    }

    if (TableHelpers::IsNoSignInEmail(result.keptEmail) &&
        !TableHelpers::IsNoSignInEmail(result.duplicateEmail)) {
        return refuse(MergeProblem::KeptAccountCannotSignIn,
                      "The account to keep can't sign in. Keep the one that can, and merge "
                      "the one without a sign-in into it.");
    }

    // Everything that points at a person, and whether each can be handled,
    // before the first row changes.
    std::vector<PersonColumn> columns = ListPersonColumns(transaction);
    for (const PersonColumn& column : columns) {
        if (!column.Covered()) {
            return refuse(MergeProblem::TableNeedsARule, column.problem);
        }
    }

    // Rows linking the two accounts go before any row moves, not after: a table
    // may well refuse a row that links a person to themselves, even for a moment,
    // and a row about to go must not make another one a copy of it.
    std::map<std::string, int64_t> selfLinksByTable;
    for (const PersonColumn& column : columns) {
        const TableRule rule = rules_.RuleFor(column.tableName);
        if (rule.selfLinkColumns.first != column.columnName) {
            continue;
        }
        const std::string table = Quote(column.tableName);
        const std::string selfLink = SelfLinkPredicate(rule, keptPersonId, duplicatePersonId);
        selfLinksByTable[column.tableName] = std::stoll(transaction.RunSqlStatementReturningOneValue(
            apply ? "WITH gone AS (DELETE FROM " + table + " WHERE " + selfLink +
                        " RETURNING 1) SELECT count(*) FROM gone"
                  : "SELECT count(*) FROM " + table + " WHERE " + selfLink));
    }

    std::map<std::string, std::vector<DbMeta::UniqueIndexInfo>> indexesByTable;
    for (const PersonColumn& column : columns) {
        auto indexes = indexesByTable.find(column.tableName);
        if (indexes == indexesByTable.end()) {
            indexes = indexesByTable.emplace(
                column.tableName, DbMeta::ListUniqueIndexes(transaction, column.tableName)).first;
        }
        const TableRule rule = rules_.RuleFor(column.tableName);
        const std::string table = Quote(column.tableName);
        const std::string personColumn = Quote(column.columnName);

        TableChange change;
        change.tableName = column.tableName;
        change.columnName = column.columnName;
        change.action = rule.action;
        const std::string selfLink = SelfLinkPredicate(rule, keptPersonId, duplicatePersonId);
        if (rule.selfLinkColumns.first == column.columnName) {
            change.deleted = selfLinksByTable[column.tableName];
        }

        // A preview still has the self-links, so each count leaves them out.
        const int64_t rowsOfDuplicate = Count(
            transaction,
            "SELECT count(*) FROM " + table + " WHERE " + personColumn + " = $1::bigint AND NOT " +
                selfLink,
            { duplicate });
        if (rowsOfDuplicate > 0 && rule.action == RowAction::Delete) {
            if (apply) {
                change.deleted = Count(
                    transaction,
                    "WITH gone AS (DELETE FROM " + table + " WHERE " + personColumn +
                        " = $1::bigint RETURNING 1) SELECT count(*) FROM gone",
                    { duplicate });
            } else {
                change.deleted = rowsOfDuplicate;
            }
        } else if (rowsOfDuplicate > 0) {
            const bool clearsFlag =
                !rule.keepKeptFlagColumn.empty() && column.columnName == rule.flagOwnerColumn;
            const bool keptHasFlag = clearsFlag && Count(
                transaction,
                "SELECT count(*) FROM " + table + " WHERE " + personColumn +
                    " = $1::bigint AND " + Quote(rule.keepKeptFlagColumn) + " IS TRUE",
                { kept }) > 0;
            const std::string conflict = ConflictPredicate(
                column.tableName, column.columnName, indexes->second, selfLink,
                keptHasFlag ? std::string_view(rule.keepKeptFlagColumn) : std::string_view());
            if (apply && !rule.addedColumn.empty()) {
                // One at most, as ColumnProblem checked.
                for (const DbMeta::UniqueIndexInfo& index :
                     IndexesWithColumn(indexes->second, column.columnName)) {
                    transaction.RunSqlStatement(
                        AddUpStatement(column.tableName, column.columnName, rule.addedColumn, index),
                        kept, duplicate);
                }
            }
            if (!conflict.empty()) {
                if (apply) {
                    change.droppedAsDuplicate = Count(
                        transaction,
                        "WITH gone AS (DELETE FROM " + table + " AS d WHERE d." + personColumn +
                            " = $2::bigint AND (" + conflict + ") RETURNING 1) "
                            "SELECT count(*) FROM gone",
                        { kept, duplicate });
                } else {
                    change.droppedAsDuplicate = Count(
                        transaction,
                        "SELECT count(*) FROM " + table + " AS d WHERE d." + personColumn +
                            " = $2::bigint AND NOT " + selfLink + " AND (" + conflict + ")",
                        { kept, duplicate });
                }
            }
            if (clearsFlag) {
                const std::string flag = Quote(rule.keepKeptFlagColumn);
                if (keptHasFlag) {
                    if (apply) {
                        change.flagsCleared = Count(
                            transaction,
                            "WITH cleared AS (UPDATE " + table + " SET " + flag + " = false WHERE " +
                                personColumn + " = $1::bigint AND " + flag + " IS TRUE RETURNING 1) "
                                "SELECT count(*) FROM cleared",
                            { duplicate });
                    } else {
                        // What is left of the duplicate's rows once the ones the
                        // kept account already has are dropped. With nothing to
                        // drop the query has no use for the kept account, and a
                        // parameter a query never names has no type for the
                        // database to infer.
                        const std::string flagged = "SELECT count(*) FROM " + table + " AS d WHERE d." +
                            personColumn + (conflict.empty() ? " = $1::bigint" : " = $2::bigint") +
                            " AND d." + flag + " IS TRUE";
                        change.flagsCleared = conflict.empty()
                            ? Count(transaction, flagged, { duplicate })
                            : Count(transaction, flagged + " AND NOT (" + conflict + ")", { kept, duplicate });
                    }
                }
            }
            if (apply) {
                change.moved = Count(
                    transaction,
                    "WITH moved AS (UPDATE " + table + " SET " + personColumn +
                        " = $1::bigint WHERE " + personColumn + " = $2::bigint RETURNING 1) "
                        "SELECT count(*) FROM moved",
                    { kept, duplicate });
            } else {
                change.moved = rowsOfDuplicate - change.droppedAsDuplicate;
            }
        }
        if (change.Affected() > 0) {
            result.tables.push_back(std::move(change));
        }
    }
    return result;
}

}  // namespace PersonMerge
