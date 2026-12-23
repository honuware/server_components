#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/create_framework_tables.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/thread_pool.h"

// Helpdesk Phase 2: the assistant's tables hold people's own words, so nobody
// reads or writes them through the generic CRUD routes, which is all Manage
// Data uses. Asked as the most powerful person there is, on the lists a new
// database is seeded with: an admin who is also a developer (manage_data).
namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

struct Attempt {
    crow::HTTPMethod method;
    std::string url;
    std::string body;
};

// Every generic route that takes a table's name.
std::vector<Attempt> AttemptsOn(const std::string& table) {
    const std::string name = R"("table_name":")" + table + R"(")";
    const std::string filter = R"("filter_pairs":[{"column_name":"id","column_value":"1"}])";
    return {
        { crow::HTTPMethod::Get, "/api/get_table_rows/" + table, "" },
        { crow::HTTPMethod::Get, "/api/get_row/" + table + "/id/1", "" },
        { crow::HTTPMethod::Get, "/api/get_rows_by_column/" + table + "/id/1/10/0", "" },
        { crow::HTTPMethod::Post, "/api/get_filtered_table_rows",
          "{" + name + R"(,"column_name":"id","asc":true,"page_size":10,"page":0,)" + filter + "}" },
        { crow::HTTPMethod::Post, "/api/get_row_by_values", "{" + name + "," + filter + "}" },
        { crow::HTTPMethod::Post, "/api/get_fk_options", "{" + name + "}" },
        { crow::HTTPMethod::Post, "/api/resolve_fk_display",
          R"({"parent_table_name":")" + table + R"(","values":["1"]})" },
        { crow::HTTPMethod::Post, "/api/add_item", "{" + name + R"(,"value":{"name":"x"}})" },
        { crow::HTTPMethod::Post, "/api/add_item_fetch_primary_key",
          "{" + name + R"(,"value":{"name":"y"}})" },
        { crow::HTTPMethod::Post, "/api/update_item",
          "{" + name + R"(,"value":{"name":"z"},"column_name":"id","column_value":"0"})" },
        { crow::HTTPMethod::Post, "/api/delete_item/" + table + "/id/0", "" },
    };
}

crow::response Send(EndpointTestHelper& helper, const Attempt& attempt) {
    crow::request request;
    request.method = attempt.method;
    request.url = attempt.url;
    request.body = attempt.body;
    crow::response response;
    helper.GetWebApp().GetApp().handle_full(request, response);
    ThreadPool::GetInstance().Shutdown();
    return response;
}

void SignInAsAdminAndDeveloper(
    Transaction& transaction, TestDatabaseUtil& testDb, EndpointTestHelper& helper) {
    DatabaseHelper db = testDb.GetDatabaseHelper();
    PopulateFrameworkTables(transaction, db, testDb.GetDatabaseInfo());
    const int64_t person = helper.SignInAsNewPerson(transaction, "admin@example.com");
    for (std::string_view role : { DbSchema::kRoleNameAdmin, DbSchema::kRoleNameDeveloper }) {
        TableHelpers::RoleAssignments(db).AddRoleAssignment(
            transaction, person,
            std::stoll(TableHelpers::Roles(db).GetRole(transaction, role)
                           .at(std::string(DbSchema::kRolesId))));
    }
}

TEST(AssistantTablesAccessTest, NoGenericRouteReadsOrWritesThemEvenForAnAdmin) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantTablesRefused", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsAdminAndDeveloper(transaction, testDb, helper);

        for (std::string_view table : DbSchema::AssistantTables()) {
            for (const Attempt& attempt : AttemptsOn(std::string(table))) {
                const crow::response response = Send(helper, attempt);
                EXPECT_EQ(response.code, 400) << attempt.url << " " << table << ": " << response.body;
                EXPECT_THAT(response.body, HasSubstr("not an allowed table"))
                    << attempt.url << " " << table;
            }
        }

        // The control: the same requests on a table that is on the lists get
        // through, so the check is what stopped the others.
        for (const Attempt& attempt : AttemptsOn(std::string(DbSchema::kRolesTable))) {
            const crow::response response = Send(helper, attempt);
            EXPECT_THAT(response.body, Not(HasSubstr("not an allowed table"))) << attempt.url;
        }
    });
    Auth::ServerConfig::Shutdown();
}

TEST(AssistantTablesAccessTest, ManageDatasSchemaDoesNotNameThem) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantTablesSchema", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        SignInAsAdminAndDeveloper(transaction, testDb, helper);

        const crow::response response = Send(helper, { crow::HTTPMethod::Get, "/api/get_db_schema", "" });
        ASSERT_EQ(response.code, 200) << response.body.substr(0, 300);
        EXPECT_THAT(response.body, HasSubstr("role_assignments"));
        EXPECT_EQ(response.body.find("assistant_"), std::string::npos);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
