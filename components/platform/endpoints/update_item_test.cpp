#include "update_item.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "endpoints/endpoint_test_helper.h"
#include "web_app.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/people.h"
#include "db_schema/permissions.h"
#include "db_schema/roles.h"
#include "sql_util/table_helpers/allowed_tables.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/database_common.h"
#include "sql_util/json/database_rest_helper.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/json_test_util.h"
#include "test/src/util/json_value_matcher.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/table_matcher.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "endpoints/console_test_helper.h"

namespace Endpoints {
    namespace
    {
        using Json::JsonPair;
        using Json::JsonPairValue;
        using JsonTestUtil::JsonPerson;

        // The person the test's requests are signed in as.
        constexpr std::string_view kCallerEmail = "caller@example.com";

        // Signs this test's requests in as a new person. With `admin`, that
        // person holds the admin role. The admin role exists either way, as it
        // does in a real database: Session::IsAdmin looks it up by name.
        void SignIn(
            Transaction& transaction,
            TestDatabaseUtil& testDb,
            EndpointTestHelper& endpointHelper,
            bool admin,
            int64_t& outPersonId) {
            auto secrets = endpointHelper.GetSecretsHelper();
            secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
                std::to_string(15LL * 60LL * 1000000LL));

            Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
            Auth::PersonInfo info{ std::string(kCallerEmail), "Caller", "Person" };
            personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");

            std::string sessionToken;
            ASSERT_TRUE(personHelper.CreateSessionToken(
                transaction, secrets, info.email, sessionToken));

            TableHelpers::People people(testDb.GetDatabaseHelper());
            KeyValueTable person = people.LookupPersonByEmail(transaction, info.email);
            outPersonId = std::stoll(person.at(std::string(DbSchema::kPeopleId)));

            TableHelpers::Roles roles(testDb.GetDatabaseHelper());
            int64_t adminRoleId = roles.AddRole(
                transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator");
            if (admin) {
                TableHelpers::RoleAssignments roleAssignments(testDb.GetDatabaseHelper());
                roleAssignments.AddRoleAssignment(transaction, outPersonId, adminRoleId);
            }

            auto cookieManager = endpointHelper.GetCookieManagerTest();
            Auth::CookieProperties cookieProperties;
            cookieProperties.path = "/";
            cookieProperties.sameSite = Auth::CookieSameSitePolicy::None;
            cookieManager->SetCookie("session_token", sessionToken, cookieProperties);
        }

        // Gives the signed-in person a permission that grants `tableName`
        // through admin_table_permissions.
        void GrantTable(
            Transaction& transaction,
            TestDatabaseUtil& testDb,
            EndpointTestHelper& endpointHelper,
            int64_t personId,
            std::string_view tableName) {
            constexpr std::string_view kPermission = "author_things";
            endpointHelper.GrantPermissionToPerson(transaction, personId, kPermission);
            TableHelpers::Permissions permissions(testDb.GetDatabaseHelper());
            KeyValueTable row = permissions.GetPermission(transaction, kPermission);
            ASSERT_FALSE(row.empty());
            endpointHelper.AddAdminTablePermission(
                transaction, tableName,
                std::stoll(row.at(std::string(DbSchema::kPermissionsId))));
        }

        // Every people row except the signed-in caller's own.
        KeyValueTableArray PeopleOtherThanCaller(
            Transaction& transaction, DatabaseHelper databaseHelper) {
            KeyValueTableArray result;
            for (const auto& row : DbCrud::GetTableRows(
                     transaction, databaseHelper, DbSchema::kPeopleTable)) {
                if (row.at(std::string(DbSchema::kPeopleEmail)) != kCallerEmail) {
                    result.push_back(row);
                }
            }
            return result;
        }

        // Adds a person row directly (not through the endpoint under test) and
        // returns its id.
        std::string AddPersonRow(
            Transaction& transaction, DatabaseHelper databaseHelper,
            std::string_view email) {
            TableHelpers::People people(databaseHelper);
            Auth::PersonHelper personHelper(databaseHelper);
            Auth::PersonInfo info{ std::string(email), "first", "last" };
            personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");
            KeyValueTable row = people.LookupPersonByEmail(transaction, email);
            return row.at(std::string(DbSchema::kPeopleId));
        }

        std::string RenameBody(const std::string& id, std::string_view newFirstName) {
            Json::JsonObject value;
            value[std::string(DbSchema::kPeopleFirstName)] = std::string(newFirstName);
            Json::JsonObject updateItem;
            updateItem["table_name"] = std::string(DbSchema::kPeopleTable);
            updateItem["column_name"] = std::string(DbSchema::kPeopleId);
            updateItem["column_value"] = id;
            updateItem["value"] = Json::Value(std::move(value));
            return Json::Value(std::move(updateItem)).ToString();
        }

        std::string FirstNameOf(
            Transaction& transaction, DatabaseHelper databaseHelper,
            std::string_view email) {
            TableHelpers::People people(databaseHelper);
            return people.LookupPersonByEmail(transaction, email)
                .at(std::string(DbSchema::kPeopleFirstName));
        }

        TEST(UpdateItemTest, UpdateItemBasic) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemBasic", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);

                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, true, personId);

				Json::Value person1 = JsonPerson(
                    "email1", "first1", "last1", "hash1");
				Json::Value person2 = JsonPerson(
                    "email2", "first2", "last2", "hash2");

				Json::JsonObject addItem1;
				addItem1["table_name"] = std::string(DbSchema::kPeopleTable);
				addItem1["value"] = std::move(person1);
				Json::JsonObject addItem2;
				addItem2["table_name"] = std::string(DbSchema::kPeopleTable);
				addItem2["value"] = std::move(person2);

                crow::request req;
                req.url = "/api/add_item";
                req.method = crow::HTTPMethod::POST;
				req.body = Json::Value(std::move(addItem1)).ToString();
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

				req.body = Json::Value(std::move(addItem2)).ToString();
                resp.clear();
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                // Get actual IDs from inserted rows
                auto rows = PeopleOtherThanCaller(transaction, databaseHelper);
                ASSERT_EQ(rows.size(), 2u);
                std::string id1;
                for (const auto& row : rows) {
                    if (row.at(std::string(DbSchema::kPeopleEmail)) == "email1") {
                        id1 = row.at(std::string(DbSchema::kPeopleId));
                    }
                }
                ASSERT_FALSE(id1.empty());

				Json::Value person3 = JsonPerson(
                    "email3", "first3", "last3", "hash3");
				Json::JsonObject updateItem;
				updateItem["table_name"] = std::string(DbSchema::kPeopleTable);
				updateItem["column_name"] = "id";
				updateItem["column_value"] = id1;
				updateItem["value"] = std::move(person3);

                req.url = "/api/update_item";
				req.body = Json::Value(std::move(updateItem)).ToString();
                resp.clear();
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 200);
                ASSERT_TRUE(CompareKeyValueTableArraysMinusColumns(
                    {
                        {
                            { std::string(DbSchema::kPeopleEmail), "email3" },
                            { std::string(DbSchema::kPeopleFirstName), "first3" },
                            { std::string(DbSchema::kPeopleLastName), "last3" },
                            { std::string(DbSchema::kPeoplePasswordHash), "hash3" }
                        },
                        {
                            { std::string(DbSchema::kPeopleEmail), "email2" },
                            { std::string(DbSchema::kPeopleFirstName), "first2" },
                            { std::string(DbSchema::kPeopleLastName), "last2" },
                            { std::string(DbSchema::kPeoplePasswordHash), "hash2" }
                        }
                    },
                    PeopleOtherThanCaller(transaction, databaseHelper),
                    DbSchema::kPeopleId, DbSchema::kPeopleCreatedAt, DbSchema::kPeopleUpdatedAt, DbSchema::kPeopleEmailVerifiedAt, DbSchema::kPeopleMustChangePassword, DbSchema::kPeopleFailedLoginAttempts, DbSchema::kPeopleLockedUntil));
                });
            Auth::ServerConfig::Shutdown();
        }

        TEST(UpdateItemTest, UpdateItemNoMessageBody) {
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemNoMessageBody", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);

                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                // Signed in, so the body's checks are reached (signed out is 401 first).
                endpointTestHelper.SignInAsNewPerson(transaction, "validator@example.com");

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::POST;
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 400);
                Json::Value body = Json::Value::FromText(resp.body);
                EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kBadRequest);
                EXPECT_EQ(body["detail"].Get<std::string>(), "No message body.");
                });
        }

        TEST(UpdateItemTest, UpdateItemNoTableName) {
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemNoTableName", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);

                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                // Signed in, so the body's checks are reached (signed out is 401 first).
                endpointTestHelper.SignInAsNewPerson(transaction, "validator@example.com");

				Json::Value person3 = JsonPerson(
                    "email3", "first3", "last3", "hash3");
				Json::JsonObject updateItem;
				updateItem["column_name"] = "id";
				updateItem["column_value"] = "1";
				updateItem["value"] = std::move(person3);

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::POST;
				req.body = Json::Value(std::move(updateItem)).ToString();
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 400);
                Json::Value body = Json::Value::FromText(resp.body);
                EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kValidationError);
                EXPECT_EQ(body["detail"].Get<std::string>(), "table_name not found.");
                });
        }

        TEST(UpdateItemTest, UpdateItemNoValue) {
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemNoValue", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);

                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                // Signed in, so the body's checks are reached (signed out is 401 first).
                endpointTestHelper.SignInAsNewPerson(transaction, "validator@example.com");

				Json::JsonObject updateItem;
				updateItem["table_name"] = std::string(DbSchema::kPeopleTable);
				updateItem["column_name"] = "id";
				updateItem["column_value"] = "1";

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::POST;
				req.body = Json::Value(std::move(updateItem)).ToString();
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 400);
                Json::Value body = Json::Value::FromText(resp.body);
                EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kValidationError);
                EXPECT_EQ(body["detail"].Get<std::string>(), "value not found.");
                });
        }

        TEST(UpdateItemTest, UpdateItemNoColumnName) {
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemNoColumnName", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);

                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                // Signed in, so the body's checks are reached (signed out is 401 first).
                endpointTestHelper.SignInAsNewPerson(transaction, "validator@example.com");

				Json::Value person3 = JsonPerson(
                    "email3", "first3", "last3", "hash3");
				Json::JsonObject updateItem;
				updateItem["table_name"] = std::string(DbSchema::kPeopleTable);
				updateItem["column_value"] = "1";
				updateItem["value"] = std::move(person3);

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::POST;
				req.body = Json::Value(std::move(updateItem)).ToString();
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 400);
                Json::Value body = Json::Value::FromText(resp.body);
                EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kValidationError);
                EXPECT_EQ(body["detail"].Get<std::string>(), "column_name not found.");
                });
        }

        TEST(UpdateItemTest, UpdateItemNoColumnValue) {
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemNoColumnValue", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);

                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                // Signed in, so the body's checks are reached (signed out is 401 first).
                endpointTestHelper.SignInAsNewPerson(transaction, "validator@example.com");

				Json::Value person3 = JsonPerson(
                    "email3", "first3", "last3", "hash3");
				Json::JsonObject updateItem;
				updateItem["table_name"] = std::string(DbSchema::kPeopleTable);
				updateItem["column_name"] = "id";
				updateItem["value"] = std::move(person3);

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::POST;
				req.body = Json::Value(std::move(updateItem)).ToString();
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 400);
                Json::Value body = Json::Value::FromText(resp.body);
                EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kValidationError);
                EXPECT_EQ(body["detail"].Get<std::string>(), "column_value not found.");
                });
        }

        // An admin still can't write to a table that is on no list.
        TEST(UpdateItemTest, UpdateItemTableNotAllowed) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemTableNotAllowed", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, true, personId);
                std::string targetId = AddPersonRow(
                    transaction, databaseHelper, "target@example.com");

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::POST;
				req.body = RenameBody(targetId, "Changed");
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                ASSERT_EQ(resp.code, 400);
                Json::Value body = Json::Value::FromText(resp.body);
                EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kValidationError);
                EXPECT_EQ(body["detail"].Get<std::string>(), "Table(people) is not an allowed table.");
                EXPECT_EQ(FirstNameOf(transaction, databaseHelper, "target@example.com"), "first");
                });
            Auth::ServerConfig::Shutdown();
        }

        // Beta feedback Phase 1.2: a base-list table is readable by anyone, but
        // changing a row needs a signed-in caller with a grant.
        TEST(UpdateItemTest, UpdateItemSignedOutIsRefused) {
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemSignedOutIsRefused", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                std::string targetId = AddPersonRow(
                    transaction, databaseHelper, "target@example.com");

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::Post;
                req.body = RenameBody(targetId, "Changed");
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                EXPECT_EQ(resp.code, 401);
                EXPECT_EQ(FirstNameOf(transaction, databaseHelper, "target@example.com"), "first");
                });
        }

        TEST(UpdateItemTest, UpdateItemWithoutGrantIsRefused) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemWithoutGrantIsRefused", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                endpointTestHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, false, personId);
                std::string targetId = AddPersonRow(
                    transaction, databaseHelper, "target@example.com");

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::Post;
                req.body = RenameBody(targetId, "Changed");
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                EXPECT_EQ(resp.code, 403);
                EXPECT_EQ(FirstNameOf(transaction, databaseHelper, "target@example.com"), "first");
                });
            Auth::ServerConfig::Shutdown();
        }

        TEST(UpdateItemTest, UpdateItemWithGrantIsAllowed) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("UpdateItemWithGrantIsAllowed", [&](Transaction& transaction) {
                DatabaseHelper databaseHelper = testDatabaseUtil.GetDatabaseHelper();
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, false, personId);
                GrantTable(transaction, testDatabaseUtil, endpointTestHelper,
                    personId, DbSchema::kPeopleTable);
                std::string targetId = AddPersonRow(
                    transaction, databaseHelper, "target@example.com");

                crow::request req;
                req.url = "/api/update_item";
                req.method = crow::HTTPMethod::Post;
                req.body = RenameBody(targetId, "Changed");
                crow::response resp;
                endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);

                EXPECT_EQ(resp.code, 200) << resp.body;
                EXPECT_EQ(FirstNameOf(transaction, databaseHelper, "target@example.com"), "Changed");
                });
            Auth::ServerConfig::Shutdown();
        }

        // ---- Beta feedback 12.2: renaming a permission takes an admin ----

        std::string PermissionUpdateBody(
            int64_t permissionId, std::string_view column, std::string_view value) {
            Json::JsonObject values;
            values[std::string(column)] = std::string(value);
            Json::JsonObject updateItem;
            updateItem["table_name"] = std::string(DbSchema::kPermissionsTable);
            updateItem["column_name"] = std::string(DbSchema::kPermissionsId);
            updateItem["column_value"] = std::to_string(permissionId);
            updateItem["value"] = Json::Value(std::move(values));
            return Json::Value(std::move(updateItem)).ToString();
        }

        int PostUpdate(EndpointTestHelper& endpointTestHelper, const std::string& body) {
            crow::request req;
            req.url = "/api/update_item";
            req.method = crow::HTTPMethod::Post;
            req.body = body;
            crow::response resp;
            endpointTestHelper.GetWebApp().GetApp().handle_full(req, resp);
            return resp.code;
        }

        // A grantee of the permissions table renaming their own permission to
        // a privileged one would pass every check of that name.
        TEST(UpdateItemTest, PermissionsGranteeCannotRenameAPermission) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("PermissionsGranteeCannotRename", [&](Transaction& transaction) {
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, false, personId);
                GrantTable(transaction, testDatabaseUtil, endpointTestHelper,
                    personId, DbSchema::kPermissionsTable);
                TableHelpers::Permissions permissions(testDatabaseUtil.GetDatabaseHelper());
                const int64_t ownId = std::stoll(permissions.GetPermission(
                    transaction, "author_things").at(std::string(DbSchema::kPermissionsId)));

                EXPECT_EQ(PostUpdate(endpointTestHelper,
                    PermissionUpdateBody(ownId, DbSchema::kPermissionsName, "admin_portal")), 403);

                EXPECT_FALSE(permissions.GetPermission(transaction, "author_things").empty());
                EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                    "SELECT COUNT(*) FROM permissions WHERE name = 'admin_portal'"), "0");
                });
            Auth::ServerConfig::Shutdown();
        }

        // The grant still lets them change a permission's other columns.
        TEST(UpdateItemTest, PermissionsGranteeChangesOtherColumns) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("PermissionsGranteeChangesOtherColumns", [&](Transaction& transaction) {
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, false, personId);
                GrantTable(transaction, testDatabaseUtil, endpointTestHelper,
                    personId, DbSchema::kPermissionsTable);
                TableHelpers::Permissions permissions(testDatabaseUtil.GetDatabaseHelper());
                const int64_t ownId = std::stoll(permissions.GetPermission(
                    transaction, "author_things").at(std::string(DbSchema::kPermissionsId)));

                EXPECT_EQ(PostUpdate(endpointTestHelper, PermissionUpdateBody(
                    ownId, DbSchema::kPermissionsDescription, "Writes things")), 200);

                EXPECT_EQ(permissions.GetPermission(transaction, "author_things")
                    .at(std::string(DbSchema::kPermissionsDescription)), "Writes things");
                });
            Auth::ServerConfig::Shutdown();
        }

        TEST(UpdateItemTest, AdminRenamesAPermission) {
            Auth::ServerConfig::Shutdown();
            Auth::ServerConfig::InitializeTestMode();
            TestDatabaseUtil testDatabaseUtil;
            testDatabaseUtil.RunInTransaction("AdminRenamesAPermission", [&](Transaction& transaction) {
                EndpointTestHelper endpointTestHelper(transaction, testDatabaseUtil);
                endpointTestHelper.AddAdminTopLevelTable(transaction, DbSchema::kPermissionsTable);
                int64_t personId = 0;
                SignIn(transaction, testDatabaseUtil, endpointTestHelper, true, personId);
                TableHelpers::Permissions permissions(testDatabaseUtil.GetDatabaseHelper());
                const int64_t id = permissions.AddPermission(
                    transaction, "old_name", "A permission");

                EXPECT_EQ(PostUpdate(endpointTestHelper,
                    PermissionUpdateBody(id, DbSchema::kPermissionsName, "new_name")), 200);

                EXPECT_FALSE(permissions.GetPermission(transaction, "new_name").empty());
                });
            Auth::ServerConfig::Shutdown();
        }

// Multi-tenant Phase 12: what the platform's support may not do on a client's site.
TEST(UpdateItemTest, SupportChangesNamesAndNoPasswordOrKeyAndNobodyChangesSupport) {
    WithConsole("update_itemSupport", [](ConsoleDeployment& server) {
        const std::string owner = server.SignInAdmin("one", "owner@example.com");
        const std::string ownerId = std::to_string(server.person);
        const auto update = [&](const std::string& table, const std::string& id,
                                const std::string& value) {
            return server.Post("one", "update_item", R"({"table_name":")" + table +
                R"(","column_name":"id","column_value":")" + id + R"(","value":)" + value + "}");
        };
        const std::string hash = server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT password_hash FROM people WHERE id = $1::bigint", ownerId);
        server.OpenAsSupport("one");
        for (const char* value : {R"({"password_hash":"x"})", R"({"email":"mine@example.com"})",
                 R"({"first_name":"A","password_hash":"x"})"}) {
            EXPECT_EQ(update("people", ownerId, value).Problem(), "support_cannot_change") << value;
        }
        EXPECT_EQ(update("config_secrets", "1", R"({"value":"x"})").Problem(),
            "support_cannot_change");
        EXPECT_NE(update("people", ownerId, R"({"first_name":"Renamed"})").Problem(),
            "support_cannot_change");
        EXPECT_EQ(server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT password_hash FROM people WHERE id = $1::bigint", ownerId), hash);

        // With an address of their own the owner could sign in as support.
        const std::string supportId = server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT id FROM people WHERE email LIKE 'platform-support@%'");
        server.As(owner);
        EXPECT_EQ(update("people", supportId, R"({"email":"mine@example.com"})").code, 403);
        EXPECT_EQ(server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM people WHERE email LIKE 'platform-support@%'"), "1");
    });
}

// Before support's first visit nobody has its address, so whoever took it would be
// made support, and an administrator, by that visit.
TEST(UpdateItemTest, NobodyTakesSupportsAddressBeforeItsFirstVisit) {
    WithConsole("update_itemSupportAddress", [](ConsoleDeployment& server) {
        const auto rename = [&](int64_t id, const std::string& email) {
            return server.Post("one", "update_item",
                R"({"table_name":"people","column_name":"id","column_value":")" +
                std::to_string(id) + R"(","value":{"email":")" + email + "\"}}");
        };
        const auto addressOf = [&](int64_t id) {
            return server.clientTxn.RunSqlStatementReturningOneValue(
                "SELECT email FROM people WHERE id = $1::bigint", std::to_string(id));
        };
        const std::string address(TableHelpers::kSupportPersonEmail);

        // Not an administrator: their permission grants them the table.
        server.SignIn("one", "desk@example.com");
        const int64_t desk = server.person;
        server.helper.GrantPermissionToPerson(server.clientTxn, desk, "author_things");
        server.helper.AddAdminTablePermission(server.clientTxn, DbSchema::kPeopleTable,
            std::stoll(TableHelpers::Permissions(server.clientDatabase)
                           .GetPermission(server.clientTxn, "author_things").at("id")));
        for (const std::string& email : {address, std::string(" Platform-Support@No-Sign-In.INVALID ")}) {
            EXPECT_EQ(rename(desk, email).code, 403) << email;
            EXPECT_EQ(addressOf(desk), "desk@example.com");
        }

        server.SignInAdmin("one", "owner@example.com");
        EXPECT_EQ(rename(server.person, address).code, 403);
        EXPECT_EQ(addressOf(server.person), "owner@example.com");
    });
}

    } // namespace
}  // namespace Endpoints
