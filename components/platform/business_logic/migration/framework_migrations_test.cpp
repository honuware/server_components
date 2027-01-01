#include "framework_migrations.h"

#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/create_framework_tables.h"
#include "business_logic/work_queue/work_queue.h"
#include "db_schema/admin_column_data_info.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/device_tokens.h"
#include "db_schema/email_verifications.h"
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
#include "migration_runner.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/table_helpers/person_merges.h"
#include "sql_util/schema/database_info.h"
#include "sql_util/table_helpers/admin_column_data_info.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "sql_util/table_helpers/platform_requests.h"
#include "sql_util/table_helpers/admin_column_redactions.h"
#include "sql_util/table_helpers/device_tokens.h"
#include "sql_util/table_helpers/email_verifications.h"
#include "sql_util/table_helpers/external_login_codes.h"
#include "sql_util/table_helpers/password_reset_tokens.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/table_helpers/site_assets.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secret_values.h"
#include "util/secrets/secrets_helper.h"
#include "util/types.h"

namespace Migration {
namespace {

TEST(FrameworkMigrationsTest, EveryIdIsNamespacedAndUnique) {
    // Framework and app migrations share one schema_migrations table, so a bare
    // id like "0001_x" from each side would collide and the second would be
    // silently skipped as already-applied.
    std::set<std::string> ids;
    const std::vector<Migration> migrations = BuildFrameworkMigrations();
    for (const Migration& migration : migrations) {
        EXPECT_EQ(migration.id.rfind(kFrameworkMigrationNamespace, 0), 0u)
            << migration.id << " is not in the framework namespace";
        EXPECT_TRUE(ids.insert(migration.id).second)
            << migration.id << " appears twice";
        EXPECT_TRUE(static_cast<bool>(migration.apply)) << migration.id;
    }
}

TEST(FrameworkMigrationsTest, IdsIncreaseInTheOrderTheyRun) {
    // Two branches that each add a migration can merge in either order. Every
    // app checks this order, so a mistake here would stop each app's own tests.
    const std::vector<Migration> migrations = BuildFrameworkMigrations();
    for (size_t i = 1; i < migrations.size(); ++i) {
        EXPECT_LT(migrations[i - 1].id, migrations[i].id)
            << migrations[i].id << " is listed after a later one";
    }
}

TEST(FrameworkMigrationsTest, SiteAssetsMigrationCreatesTheTable) {
    // The bug this exists for: registering site_assets in MakeFrameworkTables
    // covers a database built from scratch and does nothing for one that
    // already exists, so importing a theme into a live site failed with
    // `relation "site_assets" does not exist`.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SiteAssetsMigration", [&](Transaction& transaction) {
        // The harness pre-creates every table, so start from the state a real
        // pre-Phase-9 database is in.
        DbOps::DropTable(transaction, DbSchema::kSiteAssets);

        // Held in a NAMED local. BuildFrameworkMigrations() returns by value, so
        // a range-for over the call site lifetime-extends the vector only for
        // the loop — a pointer into it dangles the moment the loop ends. That
        // read survived on Linux and was an access violation on MSVC, which
        // then corrupted the heap and took ~20 unrelated tests down with it.
        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* siteAssets = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id.find("site_assets") != std::string::npos) {
                siteAssets = &migration;
            }
        }
        ASSERT_NE(siteAssets, nullptr)
            << "the site_assets migration is missing from the chain";

        siteAssets->apply(transaction);

        // Usable, not merely present: a CREATE TABLE that produced the wrong
        // columns would still satisfy a bare existence check.
        TableHelpers::SiteAssets assets(testDb.GetDatabaseHelper());
        const std::string bytes = std::string("\x89PNG\r\n\x1a\n", 8) + "image";
        assets.PutAsset(transaction, "logo.png", "png", bytes);
        EXPECT_EQ(assets.GetAssetBytes(transaction, "logo.png"), bytes);
    });
}

TEST(FrameworkMigrationsTest, PasswordResetTokensMigrationCreatesTheTable) {
    // Finishing website Phase 11.1: a database installed before the
    // forgot-password table existed gets it from `--migrate`.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PasswordResetTokensMigration", [&](Transaction& transaction) {
        DbOps::DropTable(transaction, DbSchema::kPasswordResetTokensTable);

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* passwordReset = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0002_password_reset_tokens")) {
                passwordReset = &migration;
            }
        }
        ASSERT_NE(passwordReset, nullptr)
            << "the password_reset_tokens migration is missing from the chain";

        passwordReset->apply(transaction);

        // Usable through the production helper, not merely present.
        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t personId = people.AddPerson(
            transaction, "migrated@example.com", "F", "L", "hash");
        TableHelpers::PasswordResetTokens tokens(testDb.GetDatabaseHelper());
        tokens.ReplaceForPerson(transaction, personId, "the-hash", 1);
        EXPECT_EQ(tokens.GetForPerson(transaction, personId)
                      .at(std::string(DbSchema::kPasswordResetTokensTokenHash)),
                  "the-hash");
        // The foreign key came with it: deleting the person deletes the link.
        people.DeletePerson(transaction, personId);
        EXPECT_TRUE(tokens.GetForPerson(transaction, personId).empty());

        // And a second run (the next deploy) leaves it alone.
        EXPECT_NO_THROW(passwordReset->apply(transaction));
    });
}

// VAMP Phase 22.1: a database installed before the sign-in tables existed gets
// both from `--migrate`, and the link table's foreign key and unique pair came
// with it.
TEST(FrameworkMigrationsTest, ExternalLoginsMigrationCreatesBothTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsMigration", [&](Transaction& transaction) {
        DbOps::DropTable(transaction, DbSchema::kPersonExternalLoginsTable);
        DbOps::DropTable(transaction, DbSchema::kExternalLoginCodesTable);

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* externalLogins = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0009_external_logins")) {
                externalLogins = &migration;
            }
        }
        ASSERT_NE(externalLogins, nullptr)
            << "the external logins migration is missing from the chain";

        externalLogins->apply(transaction);

        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t personId = people.AddPerson(
            transaction, "linked@example.com", "F", "L", "hash");
        TableHelpers::PersonExternalLogins logins(testDb.GetDatabaseHelper());
        logins.AddLink(transaction, personId, "google", "sub", "linked@example.com");
        TableHelpers::ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        TableHelpers::ExternalLoginCodeIdentity identity;
        identity.provider = "google";
        identity.subject = "sub";
        EXPECT_GT(codes.AddCode(transaction, "hash", identity, "site", 1), 0);

        // The foreign key came with it: deleting the person deletes the link.
        people.DeletePerson(transaction, personId);
        EXPECT_TRUE(logins.FindBySubject(transaction, "google", "sub").empty());

        // And a second run (the next deploy) leaves both alone.
        EXPECT_NO_THROW(externalLogins->apply(transaction));
    });
}

// Finishing website Phase 20.5: a database seeded before the fix still has the
// three role foreign keys marked read-only, which hides them on the CRUD
// editor's New form. Read through the helper /api/get_db_schema reads.
TEST(FrameworkMigrationsTest, RolePickersMigrationClearsTheReadOnlyFlags) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RolePickersMigration", [&](Transaction& transaction) {
        DbSchema::DatabaseInfo info("framework_test");
        PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);

        const std::pair<std::string_view, std::string_view> roleColumns[] = {
            { DbSchema::kRoleAssignmentsTable, DbSchema::kRoleAssignmentsPersonId },
            { DbSchema::kRoleAssignmentsTable, DbSchema::kRoleAssignmentsRoleId },
            { DbSchema::kRolePermissionsTable, DbSchema::kRolePermissionsRoleId },
        };
        // Put the old seed's flags back, as on a database installed before it.
        for (const auto& [table, column] : roleColumns) {
            transaction.RunSqlStatement(
                "UPDATE admin_column_data_info SET readonly = true "
                "WHERE table_name = $1 AND column_name = $2",
                std::string(table), std::string(column));
        }

        TableHelpers::AdminColumnDataInfo dataInfo(testDb.GetDatabaseHelper());
        auto readonlyOf = [&](std::string_view table, std::string_view column) {
            KeyValueTable row;
            EXPECT_TRUE(dataInfo.GetAdminColumnDataInfo(transaction, table, column, row))
                << table << "." << column;
            return row[std::string(DbSchema::kAdminColumnDataInfoReadonly)];
        };
        for (const auto& [table, column] : roleColumns) {
            ASSERT_EQ(readonlyOf(table, column), "t") << table << "." << column;
        }

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* rolePickers = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0003_role_pickers")) {
                rolePickers = &migration;
            }
        }
        ASSERT_NE(rolePickers, nullptr)
            << "the role_pickers migration is missing from the chain";

        rolePickers->apply(transaction);

        for (const auto& [table, column] : roleColumns) {
            const std::string readonly = readonlyOf(table, column);
            EXPECT_TRUE(readonly.empty() || readonly == "f")
                << table << "." << column << " is still read-only";
        }
        // A column that really is read-only keeps its flag.
        EXPECT_EQ(readonlyOf(DbSchema::kPeopleTable, DbSchema::kPeopleCreatedAt), "t");

        // And a second run (the next deploy) changes nothing.
        EXPECT_NO_THROW(rolePickers->apply(transaction));
        EXPECT_EQ(readonlyOf(DbSchema::kPeopleTable, DbSchema::kPeopleCreatedAt), "t");
    });
}

// Beta feedback 4.8 (OQ-57): an address stored with capitals before
// People::AddPerson lower-cased them is lower-cased by the migration. Read
// through the production lookup and by id.
TEST(FrameworkMigrationsTest, LowerCaseEmailsMigrationLowerCasesStoredAddresses) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LowerCaseEmailsMigration", [&](Transaction& transaction) {
        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t mixedId = people.AddPerson(transaction, "kit@example.com", "Kit", "Lee", "hash");
        int64_t lowerId = people.AddPerson(transaction, "jo@example.com", "Jo", "Ray", "hash");
        // As AddPerson stored it before 4.8: written past the helper.
        transaction.RunSqlStatement(
            "UPDATE people SET email = $1 WHERE id = $2",
            std::string("Kit.Lee@Example.COM"), StringFromInt(mixedId));
        ASSERT_EQ(people.GetPersonById(transaction, mixedId)
                      .at(std::string(DbSchema::kPeopleEmail)), "Kit.Lee@Example.COM");

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* lowerCase = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0004_lower_case_emails")) {
                lowerCase = &migration;
            }
        }
        ASSERT_NE(lowerCase, nullptr)
            << "the lower_case_emails migration is missing from the chain";

        lowerCase->apply(transaction);

        EXPECT_EQ(people.GetPersonById(transaction, mixedId)
                      .at(std::string(DbSchema::kPeopleEmail)), "kit.lee@example.com");
        EXPECT_EQ(people.LookupPersonByEmail(transaction, "kit.lee@example.com")
                      .at(std::string(DbSchema::kPeopleId)), StringFromInt(mixedId));
        EXPECT_EQ(people.GetPersonById(transaction, lowerId)
                      .at(std::string(DbSchema::kPeopleEmail)), "jo@example.com");

        // And a second run (the next deploy) changes nothing.
        EXPECT_NO_THROW(lowerCase->apply(transaction));
        EXPECT_EQ(people.GetPersonById(transaction, mixedId)
                      .at(std::string(DbSchema::kPeopleEmail)), "kit.lee@example.com");
    });
}

// Beta feedback 11.3: a database installed before the remember-me grace gets
// its two columns, and they work as the table helper uses them.
TEST(FrameworkMigrationsTest, DeviceTokenGraceMigrationAddsTheColumns) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("DeviceTokenGraceMigration", [&](Transaction& transaction) {
        // As installed before 11.3.
        transaction.RunSqlStatement(
            "ALTER TABLE device_tokens DROP COLUMN previous_secret_hash, DROP COLUMN previous_valid_until");
        TableHelpers::AdminColumnRedactions redactions(testDb.GetDatabaseHelper());
        redactions.DeleteAdminColumnRedaction(
            transaction, DbSchema::kDeviceTokensTable, DbSchema::kDeviceTokensPreviousSecretHash);
        auto previousHashRedactions = [&]() {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM admin_column_redactions WHERE table_name = $1 AND column_name = $2",
                std::string(DbSchema::kDeviceTokensTable),
                std::string(DbSchema::kDeviceTokensPreviousSecretHash));
        };
        ASSERT_EQ(previousHashRedactions(), "0");

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* grace = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0005_device_token_grace")) {
                grace = &migration;
            }
        }
        ASSERT_NE(grace, nullptr) << "the device_token_grace migration is missing from the chain";

        grace->apply(transaction);

        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t personId = people.AddPerson(transaction, "grace@example.com", "Grace", "Lee", "hash");
        TableHelpers::DeviceTokens deviceTokens(testDb.GetDatabaseHelper());
        deviceTokens.AddDeviceToken(transaction, personId, "old_hash", 60'000'000);
        const std::string uuid = deviceTokens.LookupDeviceTokensByPerson(transaction, personId)[0]
            .at(std::string(DbSchema::kDeviceTokensUuid));
        int64_t rotatedFor = 0;
        std::string newUuid;
        ASSERT_TRUE(deviceTokens.ConsumeAndRotate(
            transaction, "old_hash", uuid, "new_hash", 60'000'000, rotatedFor, newUuid));
        int64_t acceptedFor = 0;
        EXPECT_TRUE(deviceTokens.AcceptRecentlyRotated(transaction, "old_hash", acceptedFor));
        EXPECT_EQ(acceptedFor, personId);
        // The old hash is kept out of every generic read, as secret_hash is.
        EXPECT_TRUE(redactions.IsRedacted(
            transaction, DbSchema::kDeviceTokensTable, DbSchema::kDeviceTokensPreviousSecretHash));

        // And a second run (the next deploy) changes nothing.
        EXPECT_NO_THROW(grace->apply(transaction));
        EXPECT_TRUE(deviceTokens.AcceptRecentlyRotated(transaction, "old_hash", acceptedFor));
        EXPECT_EQ(previousHashRedactions(), "1");
    });
}

const Migration& ManageDataMigration(const std::vector<Migration>& migrations) {
    for (const Migration& migration : migrations) {
        if (migration.id == NamespacedMigrationId(
                kFrameworkMigrationNamespace, "0006_manage_data_permission")) {
            return migration;
        }
    }
    throw std::runtime_error("the manage_data_permission migration is missing from the chain");
}

// Beta feedback 12.1: who holds the role, read by name.
bool HoldsRole(Transaction& transaction, int64_t personId, std::string_view roleName) {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM role_assignments a JOIN roles r ON r.id = a.role_id"
        " WHERE a.person_id = $1 AND r.name = $2",
        StringFromInt(personId), std::string(roleName)) != "0";
}

int64_t AddPersonWithRoles(Transaction& transaction, DatabaseHelper databaseHelper,
                           std::string_view email, std::vector<std::string_view> roleNames) {
    TableHelpers::People people(databaseHelper);
    const int64_t personId = people.AddPerson(transaction, email, "Test", "Person", "hash");
    TableHelpers::RoleAssignments assignments(databaseHelper);
    TableHelpers::Roles roles(databaseHelper);
    for (std::string_view roleName : roleNames) {
        assignments.AddRoleAssignment(transaction, personId,
            std::stoll(roles.GetRole(transaction, roleName).at(std::string(DbSchema::kRolesId))));
    }
    return personId;
}

void EnsureRole(Transaction& transaction, DatabaseHelper databaseHelper, std::string_view name) {
    TableHelpers::Roles roles(databaseHelper);
    try {
        roles.GetRole(transaction, name);
    } catch (const std::exception&) {
        roles.AddRole(transaction, std::string(name), "test role");
    }
}

// A database from before 12.1 has no Developer role. The migration adds the
// role and its permission, and gives the role to every admin (and nobody
// else), so the admins keep Manage Data. Run again, it changes nothing.
// Security finding S3 (review finding 2): a database installed before a
// pending change kept its new address gets the column, usable through the
// production helper, and a second run leaves it alone.
TEST(FrameworkMigrationsTest, EmailChangeNewEmailMigrationAddsTheColumn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeNewEmailMigration", [&](Transaction& transaction) {
        transaction.RunSqlStatement("ALTER TABLE email_verifications DROP COLUMN new_email");

        const Migration* newEmail = nullptr;
        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0010_email_change_new_email")) {
                newEmail = &migration;
            }
        }
        ASSERT_NE(newEmail, nullptr) << "the email_change_new_email migration is missing";

        newEmail->apply(transaction);

        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t personId = people.AddPerson(
            transaction, "migrated_change@example.com", "F", "L", "hash");
        TableHelpers::EmailVerifications rows(testDb.GetDatabaseHelper(), nullptr);
        rows.ReplaceForPerson(transaction, personId, "moved@example.org", "the-hash",
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"))
                + 60'000'000);
        EXPECT_EQ(rows.GetPendingNewEmail(transaction, personId), "moved@example.org");

        EXPECT_NO_THROW(newEmail->apply(transaction));
    });
}

TEST(FrameworkMigrationsTest, ManageDataMigrationGivesDeveloperToEveryAdmin) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageDataMigration", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
        // As installed before 12.1.
        transaction.RunSqlStatement(
            "DELETE FROM role_assignments WHERE role_id IN (SELECT id FROM roles WHERE name = $1)",
            std::string(DbSchema::kRoleNameDeveloper));
        transaction.RunSqlStatement(
            "DELETE FROM role_permissions WHERE role_id IN (SELECT id FROM roles WHERE name = $1)"
            " OR permission_id IN (SELECT id FROM permissions WHERE name = $2)",
            std::string(DbSchema::kRoleNameDeveloper), std::string(DbSchema::kPermissionManageData));
        transaction.RunSqlStatement("DELETE FROM roles WHERE name = $1",
            std::string(DbSchema::kRoleNameDeveloper));
        transaction.RunSqlStatement("DELETE FROM permissions WHERE name = $1",
            std::string(DbSchema::kPermissionManageData));
        EnsureRole(transaction, databaseHelper, DbSchema::kRoleNameAdmin);
        EnsureRole(transaction, databaseHelper, DbSchema::kRoleNameInstructor);

        const int64_t admin = AddPersonWithRoles(
            transaction, databaseHelper, "admin@example.com", { DbSchema::kRoleNameAdmin });
        const int64_t adminWhoTeaches = AddPersonWithRoles(transaction, databaseHelper,
            "teaching.admin@example.com", { DbSchema::kRoleNameAdmin, DbSchema::kRoleNameInstructor });
        const int64_t instructor = AddPersonWithRoles(
            transaction, databaseHelper, "instructor@example.com", { DbSchema::kRoleNameInstructor });
        const int64_t member = AddPersonWithRoles(transaction, databaseHelper, "member@example.com", {});

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration& manageData = ManageDataMigration(migrations);
        manageData.apply(transaction);

        EXPECT_TRUE(HoldsRole(transaction, admin, DbSchema::kRoleNameDeveloper));
        EXPECT_TRUE(HoldsRole(transaction, adminWhoTeaches, DbSchema::kRoleNameDeveloper));
        EXPECT_FALSE(HoldsRole(transaction, instructor, DbSchema::kRoleNameDeveloper));
        EXPECT_FALSE(HoldsRole(transaction, member, DbSchema::kRoleNameDeveloper));
        // The role holds manage_data, read the way the endpoints read it.
        auto developerHoldsManageData = [&]() {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM role_permissions rp JOIN roles r ON r.id = rp.role_id"
                " JOIN permissions p ON p.id = rp.permission_id WHERE r.name = $1 AND p.name = $2",
                std::string(DbSchema::kRoleNameDeveloper), std::string(DbSchema::kPermissionManageData));
        };
        EXPECT_EQ(developerHoldsManageData(), "1");

        // A second run (the next deploy) changes nothing.
        auto count = [&](std::string_view table) {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM " + std::string(table));
        };
        const std::string roleRows = count("roles");
        const std::string permissionRows = count("permissions");
        const std::string assignmentRows = count("role_assignments");
        EXPECT_NO_THROW(manageData.apply(transaction));
        EXPECT_EQ(count("roles"), roleRows);
        EXPECT_EQ(count("permissions"), permissionRows);
        EXPECT_EQ(count("role_assignments"), assignmentRows);
        EXPECT_EQ(developerHoldsManageData(), "1");
    });
}

// A freshly seeded database already has the role, and its app seed decided
// who holds it. Its first --migrate (schema_migrations starts empty) must not
// hand the role to every admin, or a seed that gives it to one developer
// would be undone.
TEST(FrameworkMigrationsTest, ManageDataMigrationLeavesASeededDatabasesDevelopersAlone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageDataMigrationSeeded", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
        EnsureRole(transaction, databaseHelper, DbSchema::kRoleNameAdmin);
        EnsureRole(transaction, databaseHelper, DbSchema::kRoleNameDeveloper);
        const int64_t developer = AddPersonWithRoles(transaction, databaseHelper,
            "developer@example.com", { DbSchema::kRoleNameAdmin, DbSchema::kRoleNameDeveloper });
        const int64_t admin = AddPersonWithRoles(
            transaction, databaseHelper, "admin@example.com", { DbSchema::kRoleNameAdmin });

        ManageDataMigration(BuildFrameworkMigrations()).apply(transaction);

        EXPECT_TRUE(HoldsRole(transaction, developer, DbSchema::kRoleNameDeveloper));
        EXPECT_FALSE(HoldsRole(transaction, admin, DbSchema::kRoleNameDeveloper));
    });
}

// H14: a database installed before the work queue existed (knottyyoga's live
// one, at its next re-pin) gets work_items from `--migrate`.
TEST(FrameworkMigrationsTest, WorkItemsMigrationCreatesTheTable) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WorkItemsMigration", [&](Transaction& transaction) {
        DbOps::DropTable(transaction, DbSchema::kWorkItemsTable);

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* workItems = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0007_work_items")) {
                workItems = &migration;
            }
        }
        ASSERT_NE(workItems, nullptr) << "the work_items migration is missing from the chain";

        workItems->apply(transaction);

        // Usable through the queue, not merely present -- the unique key
        // included, which is what makes a second Start on a live key refuse.
        Work::WorkQueue queue(testDb.GetDatabaseHelper());
        std::optional<Work::WorkItem> item =
            queue.Start(transaction, "feed_import", "1", "{}", 60LL * 1000000LL);
        ASSERT_TRUE(item.has_value());
        EXPECT_FALSE(queue.Start(transaction, "feed_import", "1", "{}", 60LL * 1000000LL).has_value());
        EXPECT_TRUE(queue.Finish(transaction, item->id, item->sequenceId));

        // And a second run (the next deploy) leaves it alone.
        EXPECT_NO_THROW(workItems->apply(transaction));
    });
}

// VAMP parity Phase 12: a database installed before the merge audit existed
// gets person_merges from `--migrate`.
TEST(FrameworkMigrationsTest, PersonMergesMigrationCreatesTheTable) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesMigration", [&](Transaction& transaction) {
        DbOps::DropTable(transaction, DbSchema::kPersonMergesTable);

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* personMerges = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0008_person_merges")) {
                personMerges = &migration;
            }
        }
        ASSERT_NE(personMerges, nullptr) << "the person_merges migration is missing from the chain";

        personMerges->apply(transaction);

        // Usable, not merely present: the unique duplicate is what makes a
        // second merge of the same account refuse.
        TableHelpers::PersonMerges merges(testDb.GetDatabaseHelper());
        merges.AddMerge(transaction, 1, 2, "a@example.com", "A", "A", std::nullopt, "{}");
        EXPECT_FALSE(merges.GetMergeOfDuplicate(transaction, 2).empty());
        EXPECT_THROW(
            merges.AddMerge(transaction, 3, 2, "a@example.com", "A", "A", std::nullopt, "{}"),
            std::exception);
    });
}

TEST(FrameworkMigrationsTest, PersonMergesMigrationLeavesAnExistingTableAndItsRowsAlone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PersonMergesMigrationTwice", [&](Transaction& transaction) {
        TableHelpers::PersonMerges merges(testDb.GetDatabaseHelper());
        merges.AddMerge(transaction, 1, 2, "a@example.com", "A", "A", std::nullopt, "{}");

        for (const Migration& migration : BuildFrameworkMigrations()) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0008_person_merges")) {
                EXPECT_NO_THROW(migration.apply(transaction));
            }
        }

        EXPECT_FALSE(merges.GetMergeOfDuplicate(transaction, 2).empty());
    });
}

// Helpdesk Phase 2: a database installed before the assistant existed gets its
// tables, their indexes and its settings' defaults from `--migrate`.
TEST(FrameworkMigrationsTest, AssistantMigrationCreatesTheTablesAndSeedsTheSettings) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantMigration", [&](Transaction& transaction) {
        const auto& tables = DbSchema::AssistantTables();
        for (std::string_view table : tables) {
            DbOps::DropTable(transaction, table);
        }
        transaction.RunSqlStatement("DELETE FROM config_secrets");
        // A studio's own value stays.
        Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        secrets->AddSecret(transaction, Secrets::kAssistantRetentionDays, "7");

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* assistant = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0012_assistant")) {
                assistant = &migration;
            }
        }
        ASSERT_NE(assistant, nullptr) << "the assistant migration is missing from the chain";

        assistant->apply(transaction);

        // Usable through the helpers, the foreign keys included.
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const int64_t person = people.AddPerson(transaction, "asks@example.com", "A", "B", "hash");
        TableHelpers::AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t conversation = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");
        TableHelpers::AssistantMessages messages(testDb.GetDatabaseHelper());
        messages.AddMessage(transaction, {
            .conversationId = conversation, .position = 1, .role = "user", .contentJson = "[]" });
        for (std::string_view table : tables) {
            EXPECT_NO_THROW(transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM " + std::string(table)))
                << table;
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM pg_indexes "
                      "WHERE indexname = 'assistant_conversations_last_message_idx'"),
                  "1");

        // Each has its row, as in a new database.
        Secrets::Values::FillInAssistantSecrets([&](std::string_view key, std::string_view value) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                          "SELECT count(*) FROM config_secrets WHERE name = $1", key), "1") << key;
            const bool own = key == Secrets::kAssistantRetentionDays;
            EXPECT_EQ(secrets->LookupSecret(transaction, key), own ? "7" : value) << key;
        });

        // A second run (the next deploy) leaves the rows and the settings alone.
        EXPECT_NO_THROW(assistant->apply(transaction));
        EXPECT_EQ(messages.GetMessages(transaction, conversation).size(), 1u);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM config_secrets"), "28");

        people.DeletePerson(transaction, person);
        EXPECT_TRUE(messages.GetMessages(transaction, conversation).empty());
    });
}

// Helpdesk Phase 10: a database installed before platform_requests existed gets
// it from `--migrate`, and the next deploy's run leaves its rows alone.
TEST(FrameworkMigrationsTest, PlatformRequestsMigrationCreatesTheTableAndIsSafeTwice) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PlatformRequestsMigration", [&](Transaction& transaction) {
        DbOps::DropTable(transaction, DbSchema::kPlatformRequestsTable);

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* platformRequests = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0011_platform_requests")) {
                platformRequests = &migration;
            }
        }
        ASSERT_NE(platformRequests, nullptr) << "the migration is missing from the chain";
        platformRequests->apply(transaction);

        TableHelpers::PlatformRequests requests(testDb.GetDatabaseHelper());
        const TableHelpers::NewPlatformRequest request{
            "a", "Studio A", "Sam Staff", "staff", "sam@example.com", "question", "How?", ""};
        const int64_t id = requests.AddRequest(transaction, request);
        EXPECT_NO_THROW(platformRequests->apply(transaction));
        EXPECT_EQ(requests.GetRequest(transaction, id).at("words"), "How?");

        TableHelpers::NewPlatformRequest unknown = request;
        unknown.kind = "complaint";
        EXPECT_THROW(requests.AddRequest(transaction, unknown), std::exception)
            << "the checks came with it";
    });
}

// Helpdesk Phase 12: a database whose conversations each needed a person takes
// visitors' too, and keeps the ones it had.
TEST(FrameworkMigrationsTest, AssistantVisitorsMigrationLetsAConversationHaveAVisitor) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantVisitorsMigration", [&](Transaction& transaction) {
        // As it was before.
        transaction.RunSqlStatement(
            "ALTER TABLE assistant_conversations DROP COLUMN visitor_id CASCADE, "
            "ALTER COLUMN person_id SET NOT NULL");
        DbOps::DropTable(transaction, DbSchema::kAssistantVisitorsTable);
        DbOps::DropTable(transaction, DbSchema::kAssistantVisitorUsageDailyTable);
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const int64_t person = people.AddPerson(transaction, "asks@example.com", "A", "B", "hash");
        TableHelpers::AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t before = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* visitors = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0013_assistant_visitors")) {
                visitors = &migration;
            }
        }
        ASSERT_NE(visitors, nullptr) << "the migration is missing from the chain";
        visitors->apply(transaction);

        EXPECT_FALSE(conversations.GetConversation(transaction, before).empty());
        TableHelpers::AssistantVisitors helper(testDb.GetDatabaseHelper());
        const int64_t visitor = helper.Acknowledge(transaction, "key", "address", 1);
        const int64_t asked = conversations.AddConversation(
            transaction, TableHelpers::AskerIdOfVisitor(visitor), DbSchema::kAssistantTierVisitor,
            "t", "s");
        EXPECT_NO_THROW(visitors->apply(transaction)) << "the next deploy runs it again";
        EXPECT_FALSE(conversations.GetConversation(transaction, asked).empty());
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM pg_constraint "
                      "WHERE conname = 'assistant_conversations_one_asker_check'"), "1");

        EXPECT_THROW(transaction.RunSqlStatement(
                         "UPDATE assistant_conversations SET visitor_id = NULL"), std::exception)
            << "a conversation is always somebody's";
    });
}

// Helpdesk useful 3a: a database made before it gets the table and the house
// rules' row, keeps what it had, and the next deploy's run changes nothing.
TEST(FrameworkMigrationsTest, AssistantConversationTroublesMigrationAddsTheTableAndTheSetting) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantTroublesMigration", [&](Transaction& transaction) {
        // As it was before.
        DbOps::DropTable(transaction, DbSchema::kAssistantConversationTroublesTable);
        transaction.RunSqlStatement("DELETE FROM config_secrets");
        Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        secrets->AddSecret(transaction, Secrets::kAssistantStudioNotes, "Park behind the building.");
        const int64_t person = testDb.AddPerson(transaction, "asks@example.com", "A", "B", "hash");
        TableHelpers::AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t before = conversations.AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "t", "s");

        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        const Migration* troubles = nullptr;
        for (const Migration& migration : migrations) {
            if (migration.id == NamespacedMigrationId(
                    kFrameworkMigrationNamespace, "0014_assistant_conversation_troubles")) {
                troubles = &migration;
            }
        }
        ASSERT_NE(troubles, nullptr) << "the migration is missing from the chain";
        troubles->apply(transaction);

        TableHelpers::AssistantConversationTroubles helper;
        helper.AddTrouble(transaction, before, DbSchema::kAssistantTroubleNoWords);
        const std::string rows = "SELECT string_agg(name || '=' || value, ',' ORDER BY name) FROM config_secrets";
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(rows),
            "assistant_house_rules=,assistant_studio_notes=Park behind the building.");

        secrets->AddSecret(transaction, Secrets::kAssistantHouseRules, "Workshops are in Main Gym.");
        EXPECT_NO_THROW(troubles->apply(transaction)) << "the next deploy runs it again";
        EXPECT_EQ(helper.GetTroubles(transaction, before), std::vector<std::string>{"no_words"});
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(rows),
            "assistant_house_rules=Workshops are in Main Gym.,"
            "assistant_studio_notes=Park behind the building.");

        transaction.RunSqlStatement("DELETE FROM assistant_conversations");
        EXPECT_TRUE(helper.GetTroubles(transaction, before).empty()) << "it goes with the conversation";
    });
}

TEST(FrameworkMigrationsTest, TheChainIsSafeOnAFreshDatabaseThatAlreadyHasEverything) {
    // The case a migration chain is easiest to get wrong: `--recreate_database`
    // builds every table and records NOTHING in schema_migrations, so the next
    // `--migrate` sees the whole chain as pending and runs it against a
    // database that already has all of it. A plain CREATE TABLE there fails.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MigrationsFreshDb", [&](Transaction& transaction) {
        // The harness pre-creates every table, which IS the fresh-database
        // state — so just run the chain against it.
        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        for (const Migration& migration : migrations) {
            EXPECT_NO_THROW(migration.apply(transaction)) << migration.id;
        }
    });
}

TEST(FrameworkMigrationsTest, RunningTheChainTwiceIsSafe) {
    // Deploys re-run migrate; the second pass must skip rather than fail on a
    // table that is already there.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MigrationsTwice", [&](Transaction& transaction) {
        DbOps::DropTable(transaction, DbSchema::kSiteAssets);
        DbOps::DropTable(transaction, DbSchema::kPasswordResetTokensTable);
        DbOps::DropTable(transaction, DbSchema::kPersonExternalLoginsTable);
        DbOps::DropTable(transaction, DbSchema::kExternalLoginCodesTable);
        DbOps::DropTable(transaction, DbSchema::kWorkItemsTable);
        DbOps::DropTable(transaction, DbSchema::kPersonMergesTable);
        DbOps::DropTable(transaction, DbSchema::kPlatformRequestsTable);
        for (std::string_view table : DbSchema::AssistantTables()) {
            DbOps::DropTable(transaction, table);
        }
        MigrationRunner runner(testDb.GetDatabaseHelper());
        const std::vector<Migration> migrations = BuildFrameworkMigrations();
        for (const Migration& migration : migrations) {
            EXPECT_TRUE(runner.ApplyOne(transaction, migration)) << migration.id;
        }
        for (const Migration& migration : migrations) {
            EXPECT_FALSE(runner.ApplyOne(transaction, migration))
                << migration.id << " re-applied instead of being skipped";
        }
    });
}

}  // namespace
}  // namespace Migration
