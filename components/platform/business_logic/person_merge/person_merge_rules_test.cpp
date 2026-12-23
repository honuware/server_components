#include "business_logic/person_merge/person_merge_rules.h"

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "db_schema/device_tokens.h"
#include "db_schema/email_verifications.h"
#include "db_schema/password_reset_tokens.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/role_assignments.h"
#include "db_schema/sessions.h"

namespace PersonMerge {
namespace {

TEST(PersonMergeRulesTest, ATableWithNoRuleMovesItsRows) {
    PersonMergeRules rules;

    EXPECT_FALSE(rules.HasRule("bookings"));
    EXPECT_EQ(rules.RuleFor("bookings").action, RowAction::Move);
    EXPECT_TRUE(rules.RuleFor("bookings").keepKeptFlagColumn.empty());
}

TEST(PersonMergeRulesTest, EachKindOfRuleIsRememberedByTable) {
    PersonMergeRules rules;
    rules.DeleteRows("tokens")
        .MoveRowsKeepingKeptFlag("saved_cards", "is_default")
        .MoveRowsAddingUp("daily_counts", "messages")
        .MoveRows("skills");

    EXPECT_EQ(rules.RuleFor("tokens").action, RowAction::Delete);
    EXPECT_EQ(rules.RuleFor("saved_cards").action, RowAction::Move);
    EXPECT_EQ(rules.RuleFor("saved_cards").keepKeptFlagColumn, "is_default");
    EXPECT_TRUE(rules.HasRule("skills"));
    EXPECT_EQ(rules.RuleFor("skills").action, RowAction::Move);
    EXPECT_TRUE(rules.RuleFor("skills").addedColumn.empty());
    EXPECT_EQ(rules.RuleFor("daily_counts").action, RowAction::Move);
    EXPECT_EQ(rules.RuleFor("daily_counts").addedColumn, "messages");
    EXPECT_EQ(rules.Rules().size(), 4u);
}

TEST(PersonMergeRulesTest, ALaterRuleForTheSameTableReplacesTheEarlierOne) {
    PersonMergeRules rules;
    rules.DeleteRows("tokens").MoveRows("tokens");

    EXPECT_EQ(rules.RuleFor("tokens").action, RowAction::Move);
    EXPECT_EQ(rules.Rules().size(), 1u);
}

TEST(PersonMergeRulesTest, FrameworkRulesDeleteSignInStateAndConversationsAndMoveRoles) {
    PersonMergeRules rules = PersonMergeRules::Framework();

    for (std::string_view table : {
             DbSchema::kSessionsTable, DbSchema::kDeviceTokensTable,
             DbSchema::kEmailVerificationsTable, DbSchema::kPasswordResetTokensTable,
             DbSchema::kPersonExternalLoginsTable,
             DbSchema::kAssistantConversationsTable, DbSchema::kAssistantActionsTable }) {
        EXPECT_EQ(rules.RuleFor(table).action, RowAction::Delete) << table;
    }
    EXPECT_TRUE(rules.HasRule(DbSchema::kRoleAssignmentsTable));
    EXPECT_EQ(rules.RuleFor(DbSchema::kRoleAssignmentsTable).action, RowAction::Move);
    EXPECT_EQ(rules.RuleFor(DbSchema::kAssistantPersonUsageDailyTable).addedColumn,
              DbSchema::kAssistantPersonUsageDailyMessages);
    EXPECT_EQ(rules.Rules().size(), 9u);
}

TEST(PersonMergeRulesTest, AddBringsAnotherSetOfRulesInAndItsRuleWins) {
    PersonMergeRules rules = PersonMergeRules::Framework();
    PersonMergeRules applicationRules;
    applicationRules.MoveRowsKeepingKeptFlag("saved_cards", "is_default")
        .MoveRows(std::string(DbSchema::kSessionsTable));

    rules.Add(applicationRules);

    EXPECT_EQ(rules.RuleFor("saved_cards").keepKeptFlagColumn, "is_default");
    EXPECT_EQ(rules.RuleFor(DbSchema::kSessionsTable).action, RowAction::Move);
    EXPECT_EQ(rules.RuleFor(DbSchema::kDeviceTokensTable).action, RowAction::Delete);
}

}  // namespace
}  // namespace PersonMerge
