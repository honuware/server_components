#include "business_logic/create_framework_tables.h"

#include <algorithm>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include <gtest/gtest.h>

#include "db_schema/admin_column_data_info.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/device_tokens.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/external_login_codes.h"
#include "db_schema/password_reset_tokens.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/people.h"
#include "db_schema/site_assets.h"
#include "db_schema/permission_implications.h"
#include "db_schema/permissions.h"
#include "db_schema/role_assignments.h"
#include "db_schema/role_permissions.h"
#include "db_schema/person_merges.h"
#include "db_schema/platform_requests.h"
#include "db_schema/roles.h"
#include "db_schema/work_items.h"
#include "sql_util/schema/database_info.h"
#include "sql_util/table_helpers/admin_column_data_info.h"
#include "sql_util/table_helpers/admin_column_redactions.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secret_values.h"

// H2 extraction: framework-only stand-up. The honuware harness pre-creates the
// framework tables (MakeFrameworkTables), so most of this exercises
// PopulateFrameworkTables, the framework baseline seed a consuming app (e.g.
// CommunityFinder) composes with its own app seed. ANewDatabaseGetsEveryTableAndIndex
// runs CreateFrameworkTables itself, in the empty test database.
namespace {

// THE GUARD THIS FILE WAS MISSING.
//
// MakeFrameworkTables says which tables EXIST; CreateFrameworkTables says which
// get BUILT. Nothing compared them, and the header comment above admits why:
// "CreateFrameworkTables's DDL is exercised live by the app's
// --recreate_database" — a step no automated gate runs.
//
// So `site_assets` was registered and never created. Every database ever made
// lacked it; only framework migration 0001_site_assets produced the table, and
// a site that had never run --migrate could not store a theme's images. It took
// a studio hitting a 500 on a theme import to find it.
//
// This needs no database: both sides are static lists.
TEST(CreateFrameworkTablesTest, CreateFrameworkTablesMatchesMakeFrameworkTables) {
    DbSchema::DatabaseInfo info("framework_test");
    DbSchema::MakeFrameworkTables(info);

    std::set<std::string> registered;
    for (const std::string& table : info.GetAllTables()) {
        registered.insert(table);
    }
    std::set<std::string> created;
    for (std::string_view table : FrameworkTableCreationOrder()) {
        created.insert(std::string(table));
    }

    // Non-vacuous: an empty list on either side would satisfy the loops below.
    EXPECT_GT(registered.size(), 20u);
    EXPECT_EQ(created.size(), FrameworkTableCreationOrder().size())
        << "a table is listed twice in the creation order";

    for (const std::string& table : registered) {
        EXPECT_EQ(created.count(table), 1u)
            << "`" << table << "` is registered in MakeFrameworkTables but "
               "CreateFrameworkTables never creates it — every new database "
               "will be missing it, and only a repair migration would ever "
               "produce it. Add it to FrameworkTableCreationOrder in FK order.";
    }
    for (const std::string& table : created) {
        EXPECT_EQ(registered.count(table), 1u)
            << "`" << table << "` is created by CreateFrameworkTables but is "
               "not registered in MakeFrameworkTables, so it has no DDL.";
    }
}

// Named explicitly, because it is the one the rule was learned on.
TEST(CreateFrameworkTablesTest, SiteAssetsIsBuiltForEveryNewDatabase) {
    const auto& order = FrameworkTableCreationOrder();
    EXPECT_NE(std::find(order.begin(), order.end(), DbSchema::kSiteAssets),
              order.end())
        << "without this, a theme import cannot store its images until "
           "somebody runs --migrate";
}

TEST(CreateFrameworkTablesTest, PopulateFrameworkTablesSeedsBaseline) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "PopulateFrameworkTablesSeedsBaseline", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            // Base roles present.
            TableHelpers::Roles roles(testDb.GetDatabaseHelper());
            auto adminRole = roles.GetRole(transaction, DbSchema::kRoleNameAdmin);
            ASSERT_FALSE(adminRole.empty());
            EXPECT_FALSE(roles.GetRole(transaction, DbSchema::kRoleNameUser).empty());

            // Base framework permissions present.
            TableHelpers::Permissions perms(testDb.GetDatabaseHelper());
            EXPECT_FALSE(perms.GetPermission(transaction, "admin_portal").empty());
            EXPECT_FALSE(
                perms.GetPermission(transaction, DbSchema::kPermissionStaffAccess)
                    .empty());
            EXPECT_FALSE(
                perms.GetPermission(transaction, DbSchema::kPermissionRunScheduledJobs)
                    .empty());

            // Administrator granted exactly the three framework permissions,
            // run_scheduled_jobs among them (H13: an admin can run a job by
            // hand).
            int64_t adminRoleId =
                std::stoll(adminRole.at(std::string(DbSchema::kRolesId)));
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM role_permissions WHERE role_id = $1",
                    std::to_string(adminRoleId)),
                "3");
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM role_permissions rp "
                    "JOIN permissions p ON p.id = rp.permission_id "
                    "WHERE rp.role_id = $1 AND p.name = $2",
                    std::to_string(adminRoleId),
                    std::string(DbSchema::kPermissionRunScheduledJobs)),
                "1");
            // It gates endpoints, not a table: no CRUD access comes with it.
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT is_pricing_eligible FROM permissions WHERE name = $1",
                    std::string(DbSchema::kPermissionRunScheduledJobs)),
                "f");

            // Beta feedback 12.1: the Developer role holds manage_data and
            // nothing else; Administrator does NOT hold it (the three above),
            // and nobody is given the role here.
            const std::string developerRoleId =
                roles.GetRole(transaction, DbSchema::kRoleNameDeveloper)
                    .at(std::string(DbSchema::kRolesId));
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT string_agg(p.name, ',') FROM role_permissions rp "
                    "JOIN permissions p ON p.id = rp.permission_id "
                    "WHERE rp.role_id = $1",
                    developerRoleId),
                std::string(DbSchema::kPermissionManageData));
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM role_assignments WHERE role_id = $1",
                    developerRoleId),
                "0");
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT is_pricing_eligible FROM permissions WHERE name = $1",
                    std::string(DbSchema::kPermissionManageData)),
                "f");

            // permission_implications is on the allow-list.
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM allowed_tables WHERE name = $1",
                    std::string(DbSchema::kPermissionImplicationsTable)),
                "1");

            // people has photo support.
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM photo_support_tables "
                    "WHERE table_name = $1",
                    std::string(DbSchema::kPeopleTable)),
                "1");

            // Security redactions present (people.password_hash + the other 6;
            // device_tokens.previous_secret_hash joined in Beta feedback 11.3;
            // external_login_codes.code_hash joined in VAMP 22.1).
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM admin_column_redactions"),
                "7");
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM admin_column_redactions "
                    "WHERE table_name = $1 AND column_name = $2",
                    std::string(DbSchema::kPeopleTable),
                    std::string(DbSchema::kPeoplePasswordHash)),
                "1");

            // Framework admin metadata: people appears as a top-level table and a
            // friendly-named table.
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM admin_top_level_tables WHERE name = $1",
                    std::string(DbSchema::kPeopleTable)),
                "1");
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM admin_table_friendly_names "
                    "WHERE name = $1",
                    std::string(DbSchema::kPeopleTable)),
                "1");

            // Config-secret defaults were seeded.
            EXPECT_GT(
                std::stoll(transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM config_secrets")),
                0);

            // Tenant Theming Phase 1: every framework-registered default lands
            // as exactly one row. config_secrets.name is UNIQUE, so a key
            // defaulted on both the framework and the app side would abort this
            // seed — this is where that collision would first show up.
            Secrets::Values::FillInSecretsStringView(
                [&](std::string_view name, std::string_view value) {
                    (void)value;
                    EXPECT_EQ(
                        transaction.RunSqlStatementReturningOneValue(
                            "SELECT count(*) FROM config_secrets WHERE name = $1",
                            std::string(name)),
                        "1")
                        << "framework secret default not seeded exactly once: "
                        << name;
                });
            // The two content slots whose neutral default is framework-owned
            // (empty == "the SPA keeps its bundled asset").
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT value FROM config_secrets WHERE name = $1",
                    std::string(Secrets::kSiteFaviconUrl)),
                "");
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT value FROM config_secrets WHERE name = $1",
                    std::string(Secrets::kSiteHeroImageUrl)),
                "");
        });
}

// Finishing website Phase 11.1: the forgot-password table is built for every new
// database (no --migrate needed), and is schema only. Its token hash is a
// credential, so like email_verifications it is redacted and appears in none of
// the lists the generic CRUD endpoints take their allowed tables from.
TEST(CreateFrameworkTablesTest, PasswordResetTokensIsBuiltAndKeptOutOfTheAdminLists) {
    const auto& order = FrameworkTableCreationOrder();
    const auto position = std::find(
        order.begin(), order.end(), DbSchema::kPasswordResetTokensTable);
    ASSERT_NE(position, order.end());
    // Its foreign key needs people to exist first.
    EXPECT_LT(std::find(order.begin(), order.end(), DbSchema::kPeopleTable),
              position);

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "PasswordResetTokensKeptOutOfAdminLists", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            const std::string table(DbSchema::kPasswordResetTokensTable);
            for (const char* listTable : {
                     "admin_top_level_tables", "admin_nested_tables",
                     "allowed_tables" }) {
                EXPECT_EQ(
                    transaction.RunSqlStatementReturningOneValue(
                        std::string("SELECT count(*) FROM ") + listTable +
                            " WHERE name = $1",
                        table),
                    "0")
                    << listTable;
            }
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM admin_column_redactions "
                    "WHERE table_name = $1 AND column_name = $2",
                    table,
                    std::string(DbSchema::kPasswordResetTokensTokenHash)),
                "1");
        });
}

// VAMP Phase 22.1: the linked sign-ins and the one-time codes are built for
// every new database, and are in none of the lists the generic CRUD endpoints
// take their tables from. The code hash is a credential, so it is redacted.
TEST(CreateFrameworkTablesTest, ExternalLoginTablesAreBuiltAndKeptOutOfTheAdminLists) {
    const auto& order = FrameworkTableCreationOrder();
    const auto links = std::find(
        order.begin(), order.end(), DbSchema::kPersonExternalLoginsTable);
    ASSERT_NE(links, order.end());
    ASSERT_NE(std::find(order.begin(), order.end(), DbSchema::kExternalLoginCodesTable),
              order.end());
    // The link's foreign key needs people to exist first.
    EXPECT_LT(std::find(order.begin(), order.end(), DbSchema::kPeopleTable), links);

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "ExternalLoginTablesKeptOutOfAdminLists", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            for (std::string_view tableName : {
                     DbSchema::kPersonExternalLoginsTable,
                     DbSchema::kExternalLoginCodesTable }) {
                const std::string table(tableName);
                for (const char* listTable : {
                         "admin_top_level_tables", "admin_nested_tables",
                         "allowed_tables" }) {
                    EXPECT_EQ(
                        transaction.RunSqlStatementReturningOneValue(
                            std::string("SELECT count(*) FROM ") + listTable +
                                " WHERE name = $1",
                            table),
                        "0")
                        << listTable << " " << table;
                }
            }
            EXPECT_EQ(
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT count(*) FROM admin_column_redactions "
                    "WHERE table_name = $1 AND column_name = $2",
                    std::string(DbSchema::kExternalLoginCodesTable),
                    std::string(DbSchema::kExternalLoginCodesCodeHash)),
                "1");
        });
}

// H14: the work queue's table is built for every new database, and is
// plumbing, not data: a payload can hold an admin-entered URL, so it appears in
// none of the lists the generic CRUD endpoints take their tables from.
TEST(CreateFrameworkTablesTest, WorkItemsIsBuiltAndKeptOutOfTheAdminLists) {
    const auto& order = FrameworkTableCreationOrder();
    ASSERT_NE(std::find(order.begin(), order.end(), DbSchema::kWorkItemsTable), order.end());

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "WorkItemsKeptOutOfAdminLists", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            const std::string table(DbSchema::kWorkItemsTable);
            for (const char* listTable : {
                     "admin_top_level_tables", "admin_nested_tables",
                     "allowed_tables" }) {
                EXPECT_EQ(
                    transaction.RunSqlStatementReturningOneValue(
                        std::string("SELECT count(*) FROM ") + listTable +
                            " WHERE name = $1",
                        table),
                    "0")
                    << listTable;
            }
        });
}

// VAMP parity Phase 12: the merge audit's table is built for every new
// database, and holds names and an email address, so it appears in none of the
// lists the generic CRUD endpoints take their tables from.
TEST(CreateFrameworkTablesTest, PersonMergesIsBuiltAndKeptOutOfTheAdminLists) {
    const auto& order = FrameworkTableCreationOrder();
    ASSERT_NE(std::find(order.begin(), order.end(), DbSchema::kPersonMergesTable), order.end());

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "PersonMergesKeptOutOfAdminLists", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            const std::string table(DbSchema::kPersonMergesTable);
            for (const char* listTable : {
                     "admin_top_level_tables", "admin_nested_tables",
                     "allowed_tables" }) {
                EXPECT_EQ(
                    transaction.RunSqlStatementReturningOneValue(
                        std::string("SELECT count(*) FROM ") + listTable +
                            " WHERE name = $1",
                        table),
                    "0")
                    << listTable;
            }
        });
}

// What a new database is built with, run for real. The empty test database has
// no tables of its own, so nothing here can come from the harness, and no other
// test waits for the locks.
TEST(CreateFrameworkTablesTest, ANewDatabaseGetsEveryTableAndIndex) {
    TestDatabaseUtil testDb(TestDatabaseUtil::SchemaMode::Empty);
    testDb.RunInTransaction("CreateFrameworkTables", [&](Transaction& transaction) {
        DbSchema::DatabaseInfo info("framework_test");
        DbSchema::MakeFrameworkTables(info);

        CreateFrameworkTables(transaction, info);

        for (std::string_view table : FrameworkTableCreationOrder()) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                          "SELECT count(*) FROM pg_tables "
                          "WHERE schemaname = current_schema() AND tablename = $1", table), "1")
                << table;
        }
        for (std::string_view index : {
                 "permission_implications_permission_id_idx",
                 "login_attempts_email_kind_at_idx",
                 "login_attempts_ip_kind_at_idx",
                 "login_attempts_attempted_at_idx",
                 "auth_events_person_when_idx",
                 "auth_events_kind_when_idx",
                 "assistant_conversations_person_last_message_idx",
                 "assistant_conversations_last_message_idx",
                 "assistant_actions_person_created_idx",
                 "assistant_conversations_visitor_last_message_idx",
                 "assistant_visitors_address_created_idx" }) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                          "SELECT count(*) FROM pg_indexes WHERE indexname = $1", index), "1")
                << index;
        }
    });
}

// Helpdesk Phase 2: the assistant's tables are built for every new database,
// after people. They hold what people said to it, so they appear in none of the
// lists the generic CRUD endpoints take their tables from
// (assistant_tables_access_test sends the requests).
TEST(CreateFrameworkTablesTest, AssistantTablesAreBuiltAndKeptOutOfTheAdminLists) {
    const auto& order = FrameworkTableCreationOrder();
    const auto people = std::find(order.begin(), order.end(), DbSchema::kPeopleTable);

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "AssistantTablesKeptOutOfAdminLists", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            for (std::string_view table : DbSchema::AssistantTables()) {
                const auto position = std::find(order.begin(), order.end(), table);
                ASSERT_NE(position, order.end()) << table;
                EXPECT_LT(people, position) << table;
                for (const char* listTable : {
                         "admin_top_level_tables", "admin_nested_tables",
                         "allowed_tables" }) {
                    EXPECT_EQ(
                        transaction.RunSqlStatementReturningOneValue(
                            std::string("SELECT count(*) FROM ") + listTable +
                                " WHERE name = $1",
                            std::string(table)),
                        "0")
                        << listTable << " " << table;
                }
            }
        });
}

// Helpdesk Phase 10: every new database has platform_requests. It holds people's
// words and an address, so it's kept off the same lists
// (platform_requests_test sends the requests).
TEST(CreateFrameworkTablesTest, PlatformRequestsIsBuiltAndKeptOutOfTheAdminLists) {
    const auto& order = FrameworkTableCreationOrder();
    EXPECT_EQ(std::count(order.begin(), order.end(), DbSchema::kPlatformRequestsTable), 1);

    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "PlatformRequestsKeptOutOfAdminLists", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);
            for (const char* listTable : {
                     "admin_top_level_tables", "admin_nested_tables", "allowed_tables" }) {
                EXPECT_EQ(
                    transaction.RunSqlStatementReturningOneValue(
                        std::string("SELECT count(*) FROM ") + listTable + " WHERE name = $1",
                        std::string(DbSchema::kPlatformRequestsTable)),
                    "0")
                    << listTable;
            }
        });
}

// Beta feedback 11.3: a remember-me token's rotated-away hash is redacted like
// its current one.
TEST(CreateFrameworkTablesTest, PopulateFrameworkTablesRedactsBothDeviceTokenHashes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "RedactsBothDeviceTokenHashes", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            TableHelpers::AdminColumnRedactions redactions(testDb.GetDatabaseHelper());
            EXPECT_TRUE(redactions.IsRedacted(
                transaction, DbSchema::kDeviceTokensTable, DbSchema::kDeviceTokensSecretHash));
            EXPECT_TRUE(redactions.IsRedacted(
                transaction, DbSchema::kDeviceTokensTable, DbSchema::kDeviceTokensPreviousSecretHash));
        });
}

// Regression: the people timestamp columns are seeded so the admin CRUD editor
// renders them well — email_verified_at / created_at / updated_at as `date` columns
// (so the client formats the microsecond value) with friendly list-view headers.
// email_verified_at was previously missed entirely, surfacing as a raw microsecond
// integer under a raw `email_verified_at` header.
TEST(CreateFrameworkTablesTest, PopulateFrameworkTablesSeedsTimestampDisplayMetadata) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "PopulateFrameworkTablesSeedsTimestampDisplayMetadata",
        [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            auto htmlInputType = [&](std::string_view column) {
                return transaction.RunSqlStatementReturningOneValue(
                    "SELECT html_input_type FROM admin_column_data_info "
                    "WHERE table_name = $1 AND column_name = $2",
                    std::string(DbSchema::kPeopleTable), std::string(column));
            };
            EXPECT_EQ(htmlInputType(DbSchema::kPeopleEmailVerifiedAt), "date");
            EXPECT_EQ(htmlInputType(DbSchema::kPeopleCreatedAt), "date");
            EXPECT_EQ(htmlInputType(DbSchema::kPeopleUpdatedAt), "date");

            auto friendlyName = [&](std::string_view column) {
                return transaction.RunSqlStatementReturningOneValue(
                    "SELECT friendly_name FROM admin_column_friendly_names "
                    "WHERE table_name = $1 AND column_name = $2",
                    std::string(DbSchema::kPeopleTable), std::string(column));
            };
            EXPECT_EQ(friendlyName(DbSchema::kPeopleEmailVerifiedAt), "Email Verified");
            EXPECT_EQ(friendlyName(DbSchema::kPeopleCreatedAt), "Created");
            EXPECT_EQ(friendlyName(DbSchema::kPeopleUpdatedAt), "Updated");
        });
}

// Finishing website Phase 20.5: the CRUD editor hides a read-only column on its
// New form and never sends it, so read-only foreign keys left New Role
// Assignments with no fields. Read back through the helper /api/get_db_schema
// reads, which turns an empty flag into "readonly": "f".
TEST(CreateFrameworkTablesTest, TheRoleForeignKeysAreEditableOnTheNewForm) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "TheRoleForeignKeysAreEditableOnTheNewForm", [&](Transaction& transaction) {
            DbSchema::DatabaseInfo info("framework_test");
            PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

            TableHelpers::AdminColumnDataInfo dataInfo(testDb.GetDatabaseHelper());
            const std::pair<std::string_view, std::string_view> columns[] = {
                { DbSchema::kRoleAssignmentsTable, DbSchema::kRoleAssignmentsPersonId },
                { DbSchema::kRoleAssignmentsTable, DbSchema::kRoleAssignmentsRoleId },
                { DbSchema::kRolePermissionsTable, DbSchema::kRolePermissionsRoleId },
            };
            for (const auto& [table, column] : columns) {
                KeyValueTable row;
                ASSERT_TRUE(dataInfo.GetAdminColumnDataInfo(transaction, table, column, row))
                    << table << "." << column << " has no column data-info row";
                const std::string readonly =
                    row[std::string(DbSchema::kAdminColumnDataInfoReadonly)];
                EXPECT_TRUE(readonly.empty() || readonly == "f")
                    << table << "." << column << " is read-only: " << readonly;
                // Still required, so Create refuses an empty pick.
                EXPECT_EQ(row[std::string(DbSchema::kAdminColumnDataInfoRequired)], "t")
                    << table << "." << column;
            }
        });
}

}  // namespace
