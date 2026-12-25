#include "endpoints/console_operator.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "endpoints/console_test_helper.h"

namespace Endpoints {
namespace {

using Method = crow::HTTPMethod;

struct Route {
    Method method;
    const char* path;
    bool needsCode;
};
// Every route of the console. A new one goes here, and nowhere may it be let off.
const std::vector<Route> kConsoleRoutes = {
    {Method::Get, "platform/console", false},
    {Method::Post, "platform/console/start", false},
    {Method::Post, "platform/console/confirm", false},
    {Method::Post, "platform/console/check", false},
    {Method::Post, "platform/console/recovery_codes", true},
    {Method::Post, "platform/support_sign_ins", true},
};

void ExpectAll(ConsoleDeployment& server, const std::string& site, int code,
    const std::string& problem, const std::string& who) {
    for (const Route& route : kConsoleRoutes) {
        const auto reply = server.Send(route.method, site, route.path, "{}");
        EXPECT_EQ(reply.code, code) << who << ": " << route.path << " " << reply.body;
        EXPECT_EQ(reply.Problem(), problem) << who << ": " << route.path;
    }
}

TEST(ConsoleOperatorTest, EveryRouteIsRefusedOnAClientsSiteSignedOutAndToAnyoneElse) {
    WithConsole("ConsoleRefused", [](ConsoleDeployment& server) {
        ExpectAll(server, "platform", 401, "", "signed out");
        ExpectAll(server, "one", 401, "", "signed out, a client's site");
        server.SignInAdmin("one", "owner@example.com");
        ExpectAll(server, "one", 403, "not_platform_site", "a client's administrator");
        server.SignIn("platform", "member@example.com");
        ExpectAll(server, "platform", 403, "", "a member of the platform's site");
    });
}

TEST(ConsoleOperatorTest, WithoutACurrentCodeAnAdministratorOnlySetsOneUpAndTypesIt) {
    WithConsole("ConsoleNoCode", [](ConsoleDeployment& server) {
        server.SignInAdmin("platform", "admin@example.com");
        const auto refused = [&](const char* when) {
            for (const Route& route : kConsoleRoutes) {
                const auto reply = server.Send(route.method, "platform", route.path, "{}");
                EXPECT_EQ(reply.Problem() == "console_code_needed", route.needsCode)
                    << when << ": " << route.path << " " << reply.body;
            }
        };
        refused("never set up");
        server.SignInOperator("second@example.com");
        const auto open = server.Post("platform", "platform/console/recovery_codes");
        EXPECT_EQ(open.code, 200) << open.body;
        server.platformTxn.RunSqlStatement("UPDATE operator_sessions SET expires_us = now_us()");
        refused("ran out");
    });
}

// The person's id, their session's token and every row of the client's database are
// the attacker's own to choose. None of it is read for the console.
TEST(ConsoleOperatorTest, AClientsAdministratorWhoCanChangeTheirWholeDatabaseGetsNowhere) {
    WithConsole("ConsoleTampered", [](ConsoleDeployment& server) {
        const std::string operatorSession = server.SignInOperator();
        const int64_t operatorId = server.person;
        const std::string ownerSession = server.SignInAdmin("one", "owner@example.com");
        // They give themselves the operator's id, name, address and session.
        const std::string id = std::to_string(operatorId + 1'000'000);
        server.clientTxn.RunSqlStatement(
            "INSERT INTO people (id, email, first_name, last_name, password_hash, email_verified_at) "
            "VALUES ($1::bigint, 'operator@example.com', 'Signed', 'In', 'h', 1)", id);
        server.clientTxn.RunSqlStatement(
            "UPDATE sessions SET uuid = $1::uuid, person_id = $2::bigint WHERE uuid = $3::uuid",
            operatorSession, id, ownerSession);
        server.clientTxn.RunSqlStatement("INSERT INTO role_assignments (person_id, role_id) "
            "SELECT $1::bigint, r.id FROM roles r WHERE r.name = 'admin'", id);
        server.As(operatorSession);
        ExpectAll(server, "one", 403, "not_platform_site", "with an operator's session copied");

        // A session only their database knows is signed out everywhere else.
        const std::string own = "11111111-2222-4333-8444-555555555555";
        server.clientTxn.RunSqlStatement(
            "UPDATE sessions SET uuid = $1::uuid WHERE uuid = $2::uuid", own, operatorSession);
        server.As(own);
        ExpectAll(server, "platform", 401, "", "with their own session on the platform's site");
    });
}

TEST(ConsoleOperatorTest, NoSiteIsThePlatformsUntilTheKeyIsSet) {
    WithConsole("ConsoleUnset", [](ConsoleDeployment& server) {
        server.SignInOperator();
        const ScopedEnvironment unset({{Tenancy::kPlatformSiteKeyEnvVar, std::nullopt}});
        ExpectAll(server, "platform", 403, "not_platform_site", "unset");
        server.SignInAdmin("one", "owner@example.com");
        ExpectAll(server, "one", 403, "not_platform_site", "unset, a client's");
    });
}

TEST(ConsoleOperatorTest, AServerOfOneSiteHasNoConsole) {
    const ScopedEnvironment environment({{Tenancy::kPlatformSiteKeyEnvVar, "test-site"}});
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConsoleFixed", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        helper.SignInAsNewPerson(transaction, "a@example.com");
        crow::request request;
        request.method = Method::Get;
        request.url = "/api/platform/console";
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        EXPECT_EQ(response.code, 403) << response.body;
        EXPECT_NE(response.body.find("not_platform_site"), std::string::npos);
    });
}

TEST(ConsoleOperatorTest, WithoutTheControlDatabaseItSaysSo) {
    WithConsole("ConsoleUnavailable", [](ConsoleDeployment& server) {
        server.SignInAdmin("platform", "admin@example.com");
        server.helper.GetWebApp().SetService<Tenancy::ControlAccess>(nullptr);
        ExpectAll(server, "platform", 503, "console_unavailable", "no control access");
    });
}

TEST(ConsoleOperatorTest, SigningOutClosesIt) {
    WithConsole("ConsoleSignOut", [](ConsoleDeployment& server) {
        const std::string session = server.SignInOperator();
        EXPECT_EQ(server.Post("platform", "logout").code, 200);
        server.As(session);
        EXPECT_EQ(server.Post("platform", "platform/console/recovery_codes").code, 401);
    });
}

}  // namespace
}  // namespace Endpoints
