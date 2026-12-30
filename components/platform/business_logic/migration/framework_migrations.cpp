#include "framework_migrations.h"

#include <algorithm>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "db_schema/admin_column_data_info.h"
#include "db_schema/admin_column_redactions.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/config_secrets.h"
#include "db_schema/device_tokens.h"
#include "db_schema/email_verifications.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/external_login_codes.h"
#include "db_schema/password_reset_tokens.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/people.h"
#include "db_schema/permissions.h"
#include "db_schema/role_assignments.h"
#include "db_schema/role_permissions.h"
#include "db_schema/person_merges.h"
#include "db_schema/platform_requests.h"
#include "db_schema/roles.h"
#include "db_schema/site_assets.h"
#include "db_schema/work_items.h"
#include "migration_namespace.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/schema/database_info.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secret_values.h"

namespace Migration {

std::vector<Migration> BuildFrameworkMigrations() {
    // Framework (honuware) schema changes that must run against an
    // already-provisioned database. Each id is built with
    // NamespacedMigrationId(kFrameworkMigrationNamespace, "NNNN_name") so it
    // stays in the honuware id namespace.
    return {
        // Tenant Theming Phase 9 — site_assets holds the images a theme bundle
        // carries (a logo, a favicon, a hero).
        //
        // ⚠️ THIS COMMENT USED TO BE WRONG, and the wrongness hid a real bug
        // for the table's whole life. It read: "Registering the table in
        // MakeFrameworkTables covers a database built from scratch; it does
        // NOTHING for one that already exists."
        //
        // The first half was false. Registering a table in MakeFrameworkTables
        // gives it DDL; it does not create it. `CreateFrameworkTables` has the
        // list of tables actually built, and site_assets was never on it — so
        // NO database, however freshly created, had this table, and this
        // migration was the only thing that ever produced one. A site that had
        // never run --migrate could not store a theme's images, and the error
        // arrived at APPLY time after the dry run had reported success.
        //
        // CreateFrameworkTables now builds it, guarded by
        // CreateFrameworkTablesMatchesMakeFrameworkTables. This migration stays
        // for databases created before that fix — which is every database that
        // predates it.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0001_site_assets"),
            [](Transaction& transaction) {
                // Skip when the table is already there, because a FRESH
                // database has every table (MakeFrameworkTables built them) and
                // an EMPTY schema_migrations — so the first `--migrate` after a
                // `--recreate_database` would otherwise try to create a table
                // that exists and fail. A migration has to be safe against a
                // database in any state, not just the one it was written for.
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    if (table == DbSchema::kSiteAssets) {
                        return;
                    }
                }
                // A DatabaseInfo carrying only this table: the DDL generator
                // needs the column metadata, and the framework cannot reach the
                // app's full MakeDatabaseInfo. The name is unused by CREATE
                // TABLE — the connection already decides which database this
                // lands in.
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeSiteAssetsTable(databaseInfo);
                DbOps::CreateTable(
                    transaction, databaseInfo, DbSchema::kSiteAssets);
            },
        },
        // Finishing website Phase 11.1 — the forgot-password links. A new
        // database gets the table from CreateFrameworkTables; this brings it
        // to one installed before the table existed.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0002_password_reset_tokens"),
            [](Transaction& transaction) {
                // Skipped when present, for the same reason as 0001: a fresh
                // database already has it and an empty schema_migrations.
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    if (table == DbSchema::kPasswordResetTokensTable) {
                        return;
                    }
                }
                // Unlike site_assets, this table has a foreign key (onto
                // people), and the DDL generator types that column by looking
                // up the PARENT's metadata. A DatabaseInfo holding only this
                // table cannot describe it, so describe every framework table
                // and create just this one.
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeFrameworkTables(databaseInfo);
                DbOps::CreateTable(
                    transaction, databaseInfo,
                    DbSchema::kPasswordResetTokensTable);
            },
        },
        // Finishing website Phase 20.5 — the CRUD editor's New Role Assignments
        // form had no fields. The seed marked these three foreign keys
        // read-only, and the editor hides a read-only column on New and never
        // sends it. The seed no longer sets the flag; this clears it on a
        // database seeded before that. Only an UPDATE, so a fresh database (no
        // flag to clear) and a second run both change nothing.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0003_role_pickers"),
            [](Transaction& transaction) {
                const std::string sql =
                    "UPDATE " + std::string(DbSchema::kAdminColumnDataInfoTable)
                    + " SET " + std::string(DbSchema::kAdminColumnDataInfoReadonly)
                    + " = NULL WHERE "
                    + std::string(DbSchema::kAdminColumnDataInfoTableName) + " = $1 AND "
                    + std::string(DbSchema::kAdminColumnDataInfoColumnName) + " = $2";
                const std::pair<std::string_view, std::string_view> columns[] = {
                    { DbSchema::kRoleAssignmentsTable, DbSchema::kRoleAssignmentsPersonId },
                    { DbSchema::kRoleAssignmentsTable, DbSchema::kRoleAssignmentsRoleId },
                    { DbSchema::kRolePermissionsTable, DbSchema::kRolePermissionsRoleId },
                };
                for (const auto& [table, column] : columns) {
                    transaction.RunSqlStatement(
                        sql, std::string(table), std::string(column));
                }
            },
        },
        // Beta feedback 4.8 (OQ-57): addresses are stored lower-cased now
        // (People::AddPerson, UpdatePerson); this brings the ones stored
        // before to the same form. email is CITEXT, so the comparison must be
        // on ::text: a CITEXT `<>` ignores case and would match nothing. The
        // unique constraint is case-insensitive too, so no two rows can
        // collide. Only an UPDATE, so a fresh database and a second run both
        // change nothing.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0004_lower_case_emails"),
            [](Transaction& transaction) {
                const std::string email(DbSchema::kPeopleEmail);
                transaction.RunSqlStatement(
                    "UPDATE " + std::string(DbSchema::kPeopleTable)
                    + " SET " + email + " = lower(" + email + "::text)"
                    + " WHERE " + email + "::text <> lower(" + email + "::text)");
            },
        },
        // Beta feedback 11.3: a remember-me token rotated by one tab stays
        // good for a few seconds for the tab that sent it at the same moment
        // (DeviceTokens::ConsumeAndRotate, AcceptRecentlyRotated). A fresh
        // database gets the two columns from MakeDeviceTokensTable; IF NOT
        // EXISTS makes this a no-op there and on a second run. The old hash is
        // credential material, so it joins secret_hash on the redact list
        // (PopulateFrameworkTables seeds both on a new database).
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0005_device_token_grace"),
            [](Transaction& transaction) {
                transaction.RunSqlStatement(
                    "ALTER TABLE " + std::string(DbSchema::kDeviceTokensTable)
                    + " ADD COLUMN IF NOT EXISTS "
                    + std::string(DbSchema::kDeviceTokensPreviousSecretHash) + " VARCHAR,"
                    + " ADD COLUMN IF NOT EXISTS "
                    + std::string(DbSchema::kDeviceTokensPreviousValidUntil) + " BIGINT");
                // NOT EXISTS keeps a second run (and a freshly seeded
                // database) from adding it twice.
                const std::string redactions(DbSchema::kAdminColumnRedactionsTable);
                const std::string tableName(DbSchema::kAdminColumnRedactionsTableName);
                const std::string columnName(DbSchema::kAdminColumnRedactionsColumnName);
                transaction.RunSqlStatement(
                    "INSERT INTO " + redactions + " (" + tableName + ", " + columnName + ")"
                    + " SELECT $1::varchar, $2::varchar WHERE NOT EXISTS (SELECT 1 FROM " + redactions
                    + " WHERE " + tableName + " = $1 AND " + columnName + " = $2)",
                    std::string(DbSchema::kDeviceTokensTable),
                    std::string(DbSchema::kDeviceTokensPreviousSecretHash));
            },
        },
        // Beta feedback 12.1 (OQ-20): Manage Data becomes a developer's tool.
        // Adds the manage_data permission and the Developer role that holds
        // it, as PopulateFrameworkTables seeds them on a new database.
        //
        // Every admin of a database that predates them gets the role, so
        // nobody loses the page they had. That happens only when THIS run
        // creates the role: a freshly seeded database already has it (and an
        // empty schema_migrations), and there the app's seed decided who holds
        // it, so the first --migrate must not hand it to every admin. A second
        // run finds the role and changes nothing either.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0006_manage_data_permission"),
            [](Transaction& transaction) {
                const std::string roles(DbSchema::kRolesTable);
                const std::string rolesName(DbSchema::kRolesName);
                const std::string rolesId(DbSchema::kRolesId);
                const std::string permissions(DbSchema::kPermissionsTable);
                const std::string permissionsName(DbSchema::kPermissionsName);
                const std::string permissionsId(DbSchema::kPermissionsId);
                const std::string rolePermissions(DbSchema::kRolePermissionsTable);
                const std::string rolePermissionsRoleId(DbSchema::kRolePermissionsRoleId);
                const std::string rolePermissionsPermissionId(
                    DbSchema::kRolePermissionsPermissionId);
                const std::string assignments(DbSchema::kRoleAssignmentsTable);
                const std::string assignmentsPersonId(DbSchema::kRoleAssignmentsPersonId);
                const std::string assignmentsRoleId(DbSchema::kRoleAssignmentsRoleId);
                const std::string developer(DbSchema::kRoleNameDeveloper);
                const std::string manageData(DbSchema::kPermissionManageData);

                const bool roleExisted = !transaction.RunSqlStatementReturningKeyValueTableArray(
                    "SELECT " + rolesId + " FROM " + roles + " WHERE " + rolesName + " = $1",
                    developer).empty();

                transaction.RunSqlStatement(
                    "INSERT INTO " + permissions + " (" + permissionsName + ", "
                    + std::string(DbSchema::kPermissionsDescription) + ", "
                    + std::string(DbSchema::kPermissionsIsPricingEligible) + ")"
                    + " SELECT $1::varchar, $2::varchar, false WHERE NOT EXISTS (SELECT 1 FROM "
                    + permissions + " WHERE " + permissionsName + " = $1)",
                    manageData, std::string(DbSchema::kPermissionManageDataDescription));

                if (!roleExisted) {
                    transaction.RunSqlStatement(
                        "INSERT INTO " + roles + " (" + rolesName + ", "
                        + std::string(DbSchema::kRolesDescription) + ") VALUES ($1, $2)",
                        developer, std::string(DbSchema::kRoleDeveloperDescription));
                }

                transaction.RunSqlStatement(
                    "INSERT INTO " + rolePermissions + " (" + rolePermissionsRoleId + ", "
                    + rolePermissionsPermissionId + ")"
                    + " SELECT r." + rolesId + ", p." + permissionsId
                    + " FROM " + roles + " r, " + permissions + " p"
                    + " WHERE r." + rolesName + " = $1 AND p." + permissionsName + " = $2"
                    + " AND NOT EXISTS (SELECT 1 FROM " + rolePermissions + " rp WHERE rp."
                    + rolePermissionsRoleId + " = r." + rolesId + " AND rp."
                    + rolePermissionsPermissionId + " = p." + permissionsId + ")",
                    developer, manageData);

                if (!roleExisted) {
                    transaction.RunSqlStatement(
                        "INSERT INTO " + assignments + " (" + assignmentsPersonId + ", "
                        + assignmentsRoleId + ")"
                        + " SELECT DISTINCT a." + assignmentsPersonId + ", dev." + rolesId
                        + " FROM " + assignments + " a"
                        + " JOIN " + roles + " adm ON adm." + rolesId + " = a." + assignmentsRoleId
                        + " CROSS JOIN " + roles + " dev"
                        + " WHERE adm." + rolesName + " = $1 AND dev." + rolesName + " = $2",
                        std::string(DbSchema::kRoleNameAdmin), developer);
                }
            },
        },
        // H14 (CommunityFinder EV6): the work queue's table. A new database
        // gets it from CreateFrameworkTables; this brings it to one installed
        // before it existed, such as knottyyoga's live database at its next
        // re-pin. Skipped when present, as 0001 and 0002 are, since a fresh
        // database has every table and an empty schema_migrations. No foreign
        // keys, so a DatabaseInfo holding only this table describes it.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0007_work_items"),
            [](Transaction& transaction) {
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    if (table == DbSchema::kWorkItemsTable) {
                        return;
                    }
                }
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeWorkItemsTable(databaseInfo);
                DbOps::CreateTable(
                    transaction, databaseInfo, DbSchema::kWorkItemsTable);
            },
        },
        // VAMP parity Phase 12: the audit of one person merged into another.
        // A new database gets the table from CreateFrameworkTables; this brings
        // it to one installed before it existed. Skipped when present, as 0007
        // is. No foreign keys, so a DatabaseInfo holding only this table
        // describes it.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0008_person_merges"),
            [](Transaction& transaction) {
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    if (table == DbSchema::kPersonMergesTable) {
                        return;
                    }
                }
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakePersonMergesTable(databaseInfo);
                DbOps::CreateTable(
                    transaction, databaseInfo, DbSchema::kPersonMergesTable);
            },
        },
        // VAMP Phase 22.1: linked Google and Microsoft sign-ins, and the
        // one-time codes that carry a provider's identity to the site. A new
        // database gets both from CreateFrameworkTables; this brings one
        // installed before they existed. Numbered 0009 because 0008 is claimed
        // by another item (VAMP 12). Each table is skipped when present, as
        // 0001 and 0002 are. person_external_logins has a foreign key onto
        // people, so, as in 0002, every framework table is described and only
        // the missing ones are created.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0009_external_logins"),
            [](Transaction& transaction) {
                bool haveLinks = false;
                bool haveCodes = false;
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    if (table == DbSchema::kPersonExternalLoginsTable) {
                        haveLinks = true;
                    }
                    if (table == DbSchema::kExternalLoginCodesTable) {
                        haveCodes = true;
                    }
                }
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeFrameworkTables(databaseInfo);
                if (!haveLinks) {
                    DbOps::CreateTable(
                        transaction, databaseInfo,
                        DbSchema::kPersonExternalLoginsTable);
                }
                if (!haveCodes) {
                    DbOps::CreateTable(
                        transaction, databaseInfo,
                        DbSchema::kExternalLoginCodesTable);
                }
            },
        },
        // Security finding S3: a verified member's pending change of address
        // keeps the address the link went to, so the server can say what the
        // change is waiting on. A new database gets the column from
        // MakeEmailVerificationsTable; IF NOT EXISTS makes this a no-op there
        // and on a second run. Rows from before it are activations, which
        // have no new address.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0010_email_change_new_email"),
            [](Transaction& transaction) {
                transaction.RunSqlStatement(
                    "ALTER TABLE " + std::string(DbSchema::kEmailVerificationsTable)
                    + " ADD COLUMN IF NOT EXISTS "
                    + std::string(DbSchema::kEmailVerificationsNewEmail) + " VARCHAR");
            },
        },
        // Helpdesk Phase 10: what studios asked the platform team. A new
        // database gets the table from CreateFrameworkTables; this brings it to
        // one installed before it existed. Skipped when present, as 0008 is, and
        // like it has no foreign keys, so this table alone describes it.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0011_platform_requests"),
            [](Transaction& transaction) {
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    if (table == DbSchema::kPlatformRequestsTable) {
                        return;
                    }
                }
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakePlatformRequestsTable(databaseInfo);
                DbOps::CreateTable(
                    transaction, databaseInfo, DbSchema::kPlatformRequestsTable);
            },
        },
        // Helpdesk Phase 2: the assistant's conversations, usage and limits. A
        // new database gets the tables from CreateFrameworkTables; this brings
        // them to one installed before they existed. Each is skipped when
        // present, as 0009's are, and the indexes are IF NOT EXISTS.
        //
        // It also gives that database the settings' defaults, which a new one
        // gets from its seed. A missing row reads as the default anyway; with
        // the rows there, both kinds of database hold the same settings. A
        // setting that has a row keeps it.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0012_assistant"),
            [](Transaction& transaction) {
                std::set<std::string> present;
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    present.insert(table);
                }
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeFrameworkTables(databaseInfo);
                for (std::string_view table : DbSchema::AssistantTables()) {
                    if (present.count(std::string(table)) == 0) {
                        DbOps::CreateTable(transaction, databaseInfo, table);
                    }
                }
                DbSchema::CreateAssistantIndexes(transaction);

                const std::string secrets(DbSchema::kConfigSecretsTable);
                const std::string name(DbSchema::kConfigSecretsName);
                const std::string sql =
                    "INSERT INTO " + secrets + " (" + name + ", "
                    + std::string(DbSchema::kConfigSecretsValue) + ")"
                    + " SELECT $1::varchar, $2::varchar WHERE NOT EXISTS (SELECT 1 FROM "
                    + secrets + " WHERE " + name + " = $1)";
                Secrets::Values::FillInAssistantSecrets(
                    [&](std::string_view key, std::string_view value) {
                        transaction.RunSqlStatement(sql, std::string(key), std::string(value));
                    });
            },
        },
        // Helpdesk Phase 12: conversations with signed-out visitors. A new
        // database gets all of this from CreateFrameworkTables; this brings it
        // to one whose conversations each needed a person. Every step is
        // skipped when it's already done.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0013_assistant_visitors"),
            [](Transaction& transaction) {
                std::set<std::string> present;
                for (const std::string& table : DbMeta::ListTables(transaction)) {
                    present.insert(table);
                }
                DbSchema::DatabaseInfo databaseInfo("");
                DbSchema::MakeFrameworkTables(databaseInfo);
                for (std::string_view table : {
                         DbSchema::kAssistantVisitorsTable,
                         DbSchema::kAssistantVisitorUsageDailyTable }) {
                    if (present.count(std::string(table)) == 0) {
                        DbOps::CreateTable(transaction, databaseInfo, table);
                    }
                }

                const std::string conversations(DbSchema::kAssistantConversationsTable);
                const std::string person(DbSchema::kAssistantConversationsPersonId);
                const std::string visitor(DbSchema::kAssistantConversationsVisitorId);
                const std::string check(DbSchema::kAssistantConversationsOneAskerCheck);
                transaction.RunSqlStatement(
                    "ALTER TABLE " + conversations + " ALTER COLUMN " + person
                    + " DROP NOT NULL, ADD COLUMN IF NOT EXISTS " + visitor
                    + " BIGINT CONSTRAINT fk_" + conversations + "_" + visitor + " REFERENCES " + std::string(DbSchema::kAssistantVisitorsTable)
                    + "(" + std::string(DbSchema::kAssistantVisitorsId) + ") ON DELETE CASCADE");
                // ADD CONSTRAINT has no IF NOT EXISTS.
                transaction.RunSqlStatement(
                    "ALTER TABLE " + conversations + " DROP CONSTRAINT IF EXISTS " + check);
                transaction.RunSqlStatement(
                    "ALTER TABLE " + conversations + " ADD CONSTRAINT " + check
                    + " CHECK ((" + person + " IS NULL) <> (" + visitor + " IS NULL))");
                DbSchema::CreateAssistantVisitorIndexes(transaction);
            },
        },
        // Helpdesk useful 3a: how a conversation went wrong, and the house rules'
        // row. A new database gets both when it's built (as does one that 0012
        // has just given the assistant's tables); this brings them to one
        // installed before. The table is skipped when present, and house rules
        // already saved are kept.
        Migration{
            NamespacedMigrationId(kFrameworkMigrationNamespace,
                                  "0014_assistant_conversation_troubles"),
            [](Transaction& transaction) {
                const auto present = DbMeta::ListTables(transaction);
                if (std::find(present.begin(), present.end(),
                              DbSchema::kAssistantConversationTroublesTable) == present.end()) {
                    DbSchema::DatabaseInfo databaseInfo("");
                    DbSchema::MakeFrameworkTables(databaseInfo);
                    DbOps::CreateTable(transaction, databaseInfo,
                                       DbSchema::kAssistantConversationTroublesTable);
                }
                const std::string secrets(DbSchema::kConfigSecretsTable);
                const std::string name(DbSchema::kConfigSecretsName);
                transaction.RunSqlStatement(
                    "INSERT INTO " + secrets + " (" + name + ", "
                        + std::string(DbSchema::kConfigSecretsValue)
                        + ") SELECT $1::varchar, '' WHERE NOT EXISTS (SELECT 1 FROM " + secrets
                        + " WHERE " + name + " = $1)",
                    std::string(Secrets::kAssistantHouseRules));
            },
        },
    };
}

}  // namespace Migration
