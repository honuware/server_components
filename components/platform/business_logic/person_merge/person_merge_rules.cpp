#include "business_logic/person_merge/person_merge_rules.h"

#include <utility>

#include "db_schema/assistant_tables.h"
#include "db_schema/device_tokens.h"
#include "db_schema/email_verifications.h"
#include "db_schema/password_reset_tokens.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/role_assignments.h"
#include "db_schema/sessions.h"

namespace PersonMerge {

PersonMergeRules PersonMergeRules::Framework() {
    PersonMergeRules rules;
    // The duplicate's way into the system goes with it: a session, a remembered
    // device or a linked Google or Microsoft sign-in that survived the merge
    // would sign whoever made the duplicate in as the kept account, and a
    // pending verification or password reset is for an address that is no
    // longer in use. If a linked sign-in really is the kept person's, they can
    // link it again from their own account.
    rules.DeleteRows(DbSchema::kSessionsTable);
    rules.DeleteRows(DbSchema::kDeviceTokensTable);
    rules.DeleteRows(DbSchema::kEmailVerificationsTable);
    rules.DeleteRows(DbSchema::kPasswordResetTokensTable);
    rules.DeleteRows(DbSchema::kPersonExternalLoginsTable);
    // Both accounts' roles end up on the one that is kept. A role both had is
    // kept once (the unique person-and-role constraint).
    rules.MoveRows(DbSchema::kRoleAssignmentsTable);
    // What the duplicate said to the assistant was private to that account, so it
    // isn't shown to whoever keeps the other (Helpdesk Phase 2). The notices they
    // acknowledged have no rule, so they move.
    rules.DeleteRows(DbSchema::kAssistantConversationsTable);
    rules.DeleteRows(DbSchema::kAssistantActionsTable);
    // What each sent on the same day is added up: the person's limits count it all.
    rules.MoveRowsAddingUp(
        DbSchema::kAssistantPersonUsageDailyTable, DbSchema::kAssistantPersonUsageDailyMessages);
    return rules;
}

PersonMergeRules& PersonMergeRules::MoveRows(std::string_view tableName) {
    rules_[std::string(tableName)] = TableRule{ RowAction::Move, {} };
    return *this;
}

PersonMergeRules& PersonMergeRules::DeleteRows(std::string_view tableName) {
    rules_[std::string(tableName)] = TableRule{ RowAction::Delete, {} };
    return *this;
}

PersonMergeRules& PersonMergeRules::MoveRowsKeepingKeptFlag(
    std::string_view tableName, std::string_view flagColumn, std::string_view ownerColumn) {
    rules_[std::string(tableName)] =
        TableRule{ RowAction::Move, std::string(flagColumn), std::string(ownerColumn) };
    return *this;
}

PersonMergeRules& PersonMergeRules::MoveRowsAddingUp(
    std::string_view tableName, std::string_view addedColumn) {
    TableRule rule;
    rule.addedColumn = std::string(addedColumn);
    rules_[std::string(tableName)] = std::move(rule);
    return *this;
}

PersonMergeRules& PersonMergeRules::MoveRowsDroppingSelfLinks(
    std::string_view tableName, std::string_view firstColumn, std::string_view secondColumn) {
    TableRule rule;
    rule.selfLinkColumns = { std::string(firstColumn), std::string(secondColumn) };
    rules_[std::string(tableName)] = std::move(rule);
    return *this;
}

PersonMergeRules& PersonMergeRules::AfterMerge(AfterMergeStep step) {
    afterMergeSteps_.push_back(std::move(step));
    return *this;
}

PersonMergeRules& PersonMergeRules::RefuseAccountsWithEmailDomain(std::string_view domain) {
    refusedEmailDomain_ = std::string(domain);
    return *this;
}

PersonMergeRules& PersonMergeRules::RefuseTheSignedInAccountAsDuplicate() {
    refuseSignedInAccount_ = true;
    return *this;
}

PersonMergeRules& PersonMergeRules::Add(const PersonMergeRules& other) {
    for (const auto& [tableName, rule] : other.rules_) {
        rules_[tableName] = rule;
    }
    if (!other.refusedEmailDomain_.empty()) {
        refusedEmailDomain_ = other.refusedEmailDomain_;
    }
    refuseSignedInAccount_ = refuseSignedInAccount_ || other.refuseSignedInAccount_;
    // A copy, so that adding a set of rules to itself is safe.
    const std::vector<AfterMergeStep> steps = other.afterMergeSteps_;
    afterMergeSteps_.insert(afterMergeSteps_.end(), steps.begin(), steps.end());
    return *this;
}

bool PersonMergeRules::HasRule(std::string_view tableName) const {
    return rules_.find(tableName) != rules_.end();
}

TableRule PersonMergeRules::RuleFor(std::string_view tableName) const {
    auto found = rules_.find(tableName);
    return found == rules_.end() ? TableRule{} : found->second;
}

}  // namespace PersonMerge
