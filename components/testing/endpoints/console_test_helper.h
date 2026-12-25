#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/console/authenticator_code.h"
#include "business_logic/tenancy/control_database.h"
#include "business_logic/tenancy/platform_site.h"
#include "business_logic/tenancy/tenant_header.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/roles.h"
#include "db_schema/tenants.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/apart_transaction_provider.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"
#include "test/src/util/scoped_environment.h"
#include "util/clock.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

// A server with many sites, for the tests of the platform's console: the clients'
// sites "one" and "two" in one database, and the platform's own, "platform", in
// another, which has the control tables too.
struct ConsoleDeployment {
    struct Reply {
        int code = 0;
        std::string body;
        Json::Value json;
        // The "code" of a problem, or empty.
        std::string Problem() const {
            return json.HasChild("code", nullptr) ? json["code"].Get<std::string>() : "";
        }
    };

    ConsoleDeployment(Transaction& clientTransaction, Transaction& platformTransaction,
        TestDatabaseUtil& clientDb, DatabaseHelper platformDb)
        : clientTxn(clientTransaction), platformTxn(platformTransaction),
          helper(clientTransaction, clientDb), clientDatabase(clientDb.GetDatabaseHelper()),
          platformDatabase(platformDb) {
        CreateTenantDomainsTable(platformTxn);
        CreateConsoleTables(platformTxn);
        for (const char* key : {"one", "two", "platform"}) {
            TableHelpers::TenantRow row;
            row.siteKey = key;
            row.databaseName = std::string("console_test_") + key;
            row.displayName = std::string("Site ") + key;
            row.status = std::string(DbSchema::kTenantStatusActive);
            row.maxConnections = 1;
            TableHelpers::Tenants(platformDb).Insert(platformTxn, row);
            tenantIds[key] = std::stoll(platformTxn.RunSqlStatementReturningOneValue(
                "SELECT id FROM tenants WHERE site_key = $1", std::string(key)));
            platformTxn.RunSqlStatement(
                "INSERT INTO tenant_domains (tenant_id, domain, is_primary, status) "
                "VALUES ($1::bigint, $2, TRUE, 'active')",
                std::to_string(tenantIds[key]), std::string(key) + ".example.com");
        }
        // As every real site has.
        for (Transaction* transaction : {&clientTxn, &platformTxn}) {
            if (transaction->RunSqlStatementReturningKeyValueTableArray(
                    "SELECT id FROM roles WHERE name = $1", DbSchema::kRoleNameAdmin).empty()) {
                TableHelpers::Roles(clientDatabase).AddRole(
                    *transaction, DbSchema::kRoleNameAdmin, "Administrator");
            }
        }
        control = std::make_shared<Tenancy::ControlAccess>(Tenancy::ControlAccess{platformDb,
            std::make_shared<ApartTransactionProvider>(platformTxn),
            std::make_shared<Secrets::SecretsAtRest>(Blob(32, std::byte{7}))});
        helper.GetWebApp().SetService(control);

        const auto clientConnection = std::make_shared<ApartTransactionProvider>(clientTxn);
        const auto platformConnection = std::make_shared<ApartTransactionProvider>(platformTxn);
        helper.GetWebApp().SetTenantResourceRegistry(
            std::make_shared<Tenancy::TenantResourceRegistry>(
                [=, this](const Tenancy::TenantContext& context) {
                    const bool platform = context.siteKey == "platform";
                    auto resources = std::make_shared<Tenancy::TenantResources>();
                    resources->context = context;
                    resources->databaseHelper = platform ? platformDatabase : clientDatabase;
                    resources->transactionProvider =
                        platform ? platformConnection : clientConnection;
                    resources->secretsHelper = helper.GetSecretsHelper();
                    resources->mailHelper = helper.GetMailHelper();
                    return resources;
                }));
        helper.GetWebApp().SetTenantResolver(
            std::make_shared<Tenancy::ControlDbTenantResolver>(
                std::make_shared<ApartTransactionProvider>(platformTxn), platformDb),
            Tenancy::TenancyMode::Control);
    }

    // Signs in as somebody new on the site, and gives their session's token.
    std::string SignIn(const std::string& site, const std::string& email) {
        person = helper.SignInAsNewPerson(TransactionOf(site), email);
        return Session();
    }
    std::string SignInAdmin(const std::string& site, const std::string& email) {
        const std::string session = SignIn(site, email);
        Transaction& transaction = TransactionOf(site);
        TableHelpers::RoleAssignments(clientDatabase).AddRoleAssignment(transaction, person,
            std::stoll(TableHelpers::Roles(clientDatabase)
                           .GetRole(transaction, DbSchema::kRoleNameAdmin).at("id")));
        return session;
    }
    // An administrator of the platform with the console open.
    std::string SignInOperator(const std::string& email = "operator@example.com") {
        const std::string session = SignInAdmin("platform", email);
        const Reply started = Post("platform", "platform/console/start");
        EXPECT_EQ(started.code, 200) << started.body;
        authenticatorKey =
            Console::FromBase32(started.json["key"].Get<std::string>()).value_or("");
        const Reply confirmed =
            Post("platform", "platform/console/confirm", CodeBody(CodeNow()));
        EXPECT_EQ(confirmed.code, 200) << confirmed.body;
        return session;
    }
    // What the authenticator shows `stepsAhead` steps from now.
    std::string CodeNow(int stepsAhead = 0) const {
        return Console::AuthenticatorCode(
            authenticatorKey, Console::StepAt(Util::NowUs()) + stepsAhead);
    }
    static std::string CodeBody(const std::string& code) { return R"({"code":")" + code + "\"}"; }

    std::string Session() const {
        const auto& cookies = helper.GetCookieManagerTest()->GetCookies();
        const auto found = cookies.find("session_token");
        return found == cookies.end() ? "" : found->second;
    }
    void As(const std::string& session) {
        helper.GetCookieManagerTest()->ClearCookies();
        if (!session.empty()) helper.GetCookieManagerTest()->SetCookie("session_token", session, {});
    }

    Reply Send(crow::HTTPMethod method, const std::string& site, const std::string& path,
        const std::string& body) {
        crow::request request;
        request.method = method;
        request.url = "/api/" + path;
        request.body = body;
        request.add_header(std::string(Tenancy::kSiteHeaderName), site);
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        ThreadPool::Shutdown();  // any emails
        Reply reply{response.code, response.body, {}};
        if (!response.body.empty()) reply.json = Json::Value::FromText(response.body);
        return reply;
    }
    Reply Post(const std::string& site, const std::string& path, const std::string& body = "{}") {
        return Send(crow::HTTPMethod::Post, site, path, body);
    }
    Reply Get(const std::string& site, const std::string& path) {
        return Send(crow::HTTPMethod::Get, site, path, "");
    }

    // As an operator with the console open: the token of a new link to the site.
    std::string SupportToken(const std::string& site) {
        const Reply reply = Post("platform", "platform/support_sign_ins",
            R"({"site_key":")" + site + R"(","reason":"They asked about a refund"})");
        EXPECT_EQ(reply.code, 200) << reply.body;
        const std::string url = reply.code == 200 ? reply.json["url"].Get<std::string>() : "";
        const size_t at = url.find('#');
        return at == std::string::npos ? "" : url.substr(at + 1);
    }
    // Opens the site as support, and leaves the test's requests signed in there.
    std::string OpenAsSupport(const std::string& site) {
        SignInOperator();
        const std::string token = SupportToken(site);
        As("");
        const Reply reply = Post(site, "support/sign_in", R"({"token":")" + token + "\"}");
        EXPECT_EQ(reply.code, 200) << reply.body;
        return Session();
    }

    Transaction& TransactionOf(const std::string& site) {
        return site == "platform" ? platformTxn : clientTxn;
    }
    // One value of the control database.
    std::string Control(const std::string& sql) {
        return platformTxn.RunSqlStatementReturningOneValue(sql);
    }

    Transaction& clientTxn;
    Transaction& platformTxn;
    EndpointTestHelper helper;
    DatabaseHelper clientDatabase;
    DatabaseHelper platformDatabase;
    Tenancy::ControlAccessPtr control;
    std::map<std::string, int64_t> tenantIds;
    std::string authenticatorKey;
    int64_t person = 0;
};

inline void WithConsole(const char* name, const std::function<void(ConsoleDeployment&)>& test) {
    const ScopedEnvironment environment({{Tenancy::kPlatformSiteKeyEnvVar, "platform"}});
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper platformDb =
        support.EnsureNamedDatabase("test_honuware_tenant_b", support.GetDatabaseInfo());
    TestDatabaseUtil clientDb;
    clientDb.RunInTransaction(name, [&](Transaction& clientTxn) {
        platformDb.RunInTransaction(name, [&](Transaction& platformTxn) {
            ConsoleDeployment deployment(clientTxn, platformTxn, clientDb, platformDb);
            test(deployment);
        });
    });
    Auth::ServerConfig::Shutdown();
}
