#include "route_census.h"

#include <set>
#include <sstream>

#include <gtest/gtest.h>

#include "business_logic/auth/server_config.h"
#include "endpoint_test_helper.h"
#include "test/src/util/database_test_helper.h"

namespace {

// The framework's own reviewed public routes (Beta feedback 12.2). Each one
// answers a signed-out caller with something other than 401, on purpose. An
// app adds its own list the same way, from one of its test files.
const RouteCensus::PublicRouteRegistrar g_frameworkPublicRoutes({
    { "GET", "/api/health", "The load balancer's health check." },
    { "GET", "/api/site_info", "The site's name, theme and fonts, read before anyone signs in." },
    { "GET", "/api/site_asset/<string>", "The site's logo and icons, shown on every page." },
    { "GET", "/api/site_font_face/<int>", "The site's uploaded font files, used on every page." },
    { "GET", "/api/public_photo/<string>/<int>/<int>/<int>", "Photos of public rows (classes, products), at a size." },
    { "GET", "/api/image_upload_limit", "The upload limit, a number with nothing private in it." },
    { "GET", "/api/page_head", "A page's title and description, which the served page already carries." },
    { "GET", "/robots.txt", "What crawlers may read: for search engines, signed out by nature." },
    { "GET", "/sitemap.xml", "The public pages' addresses, for search engines." },
    { "POST", "/api/login", "Signing in." },
    { "POST", "/api/logout", "Signing out answers the same whether or not you were signed in." },
    { "POST", "/api/register", "Creating an account." },
    { "POST", "/api/remember", "Signing back in from the remember-me cookie." },
    { "POST", "/api/verify", "Activating an account from its emailed code." },
    { "POST", "/api/forgot_password", "Asking for a reset link; answers the same for every address." },
    { "POST", "/api/reset_password", "Setting a new password from the emailed link." },
    { "GET", "/api/me", "Says whether you are signed in." },
    { "GET", "/api/get_table_rows/<string>", "The generic read: signed out, only the public tables." },
    { "GET", "/api/account_activation/<string>/<string>", "The emailed activation link: the token in the address is the credential." },
    { "GET", "/api/test_tenant_echo", "Test-only: registered by honuware's tenancy tests, never by an app." },
    { "POST", "/api/get_filtered_table_rows", "The generic read: signed out, only the public tables." },
    { "POST", "/api/get_row_by_values", "The generic read: signed out, only the public tables." },
    { "POST", "/api/get_fk_options", "The generic read: signed out, only the public tables." },
    { "POST", "/api/resolve_fk_display", "The generic read: signed out, only the public tables." },
});

RouteCensus::Candidate Get(const std::string& rule) {
    return RouteCensus::Candidate{ crow::HTTPMethod::Get, rule };
}

// Crow's debug print: a method name, then the tree, each level indented 3
// spaces more. Simple nodes are merged, so a key can hold several segments.
TEST(RouteCensusTest, ParseRoutingTreeRebuildsEachPath) {
    const std::vector<std::string> lines = {
        "GET",
        "\xE2\x94\x94\xE2\x9E\x99 ROOT",
        "   \xE2\x94\x94\xE2\x9E\x9D /api/",
        "      \xE2\x94\x94\xE2\x9E\x9D health",
        "      \xE2\x94\x94\xE2\x9E\x9D row/",
        "         \xE2\x94\x94\xE2\x9E\x9D <int>",
        "POST",
        "\xE2\x94\x94\xE2\x9E\x99 ROOT",
        "   \xE2\x94\x94\xE2\x9E\x9D /api/login",
    };

    auto candidates = RouteCensus::ParseRoutingTree(lines);

    std::set<std::string> rules;
    for (const auto& candidate : candidates) {
        rules.insert(RouteCensus::MethodName(candidate.method) + " " + candidate.rule);
    }
    EXPECT_EQ(rules, (std::set<std::string>{
        "GET /api/",
        "GET /api/health",
        "GET /api/row/",
        "GET /api/row/<int>",
        "POST /api/login",
    }));
}

// Anything Crow logs at Debug that isn't part of the tree is skipped.
TEST(RouteCensusTest, ParseRoutingTreeSkipsOtherLines) {
    const std::vector<std::string> lines = {
        "Cannot match rules /x",
        "   \xE2\x94\x94\xE2\x9E\x9D /orphan",
        "GET",
        "\xE2\x94\x94\xE2\x9E\x99 ROOT",
        "   \xE2\x94\x94\xE2\x9E\x9D /api/health",
    };

    auto candidates = RouteCensus::ParseRoutingTree(lines);

    ASSERT_EQ(candidates.size(), 1u);
    EXPECT_EQ(candidates[0].rule, "/api/health");
}

TEST(RouteCensusTest, ConcreteUrlFillsEachParameter) {
    EXPECT_EQ(RouteCensus::ConcreteUrl("/api/x/<string>/<int>/<int>"), "/api/x/census/1/1");
    EXPECT_EQ(RouteCensus::ConcreteUrl("/api/health"), "/api/health");
}

TEST(RouteCensusTest, IsRouteTellsCrowsMissFromAnEndpointsAnswer) {
    EXPECT_FALSE(RouteCensus::IsRoute({ 404, "" }));
    EXPECT_FALSE(RouteCensus::IsRoute({ 405, "" }));
    EXPECT_TRUE(RouteCensus::IsRoute({ 404, R"({"error":"No such row"})" }));
    EXPECT_TRUE(RouteCensus::IsRoute({ 401, "" }));
    EXPECT_TRUE(RouteCensus::IsRoute({ 200, "" }));
}

TEST(RouteCensusTest, FindPublicRouteMatchesMethodAndRule) {
    EXPECT_NE(RouteCensus::FindPublicRoute(Get("/api/health")), nullptr);
    EXPECT_EQ(RouteCensus::FindPublicRoute(
        RouteCensus::Candidate{ crow::HTTPMethod::Post, "/api/health" }), nullptr);
    EXPECT_EQ(RouteCensus::FindPublicRoute(Get("/api/get_db_schema")), nullptr);
}

// The census itself. Every route this executable serves (the framework's, and
// the app's when an app links these tests) is sent signed out. Each must
// answer 401 unless it is on a reviewed public list. A new endpoint therefore
// starts private, and making one public is a reviewed change with a reason.
TEST(RouteCensusTest, EverySignedOutRouteIsRefusedUnlessPublic) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RouteCensus", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& webApp = endpointHelper.GetWebApp();

        const auto candidates = RouteCensus::ListCandidates(webApp);
        ASSERT_FALSE(candidates.empty()) << "Crow printed no routing tree";

        std::set<std::string> routes;
        std::ostringstream unexpected;
        for (const auto& candidate : candidates) {
            if (candidate.method == crow::HTTPMethod::Head
                || candidate.method == crow::HTTPMethod::Options) {
                continue;
            }
            const auto probe = RouteCensus::ProbeRoute(webApp, candidate);
            if (!RouteCensus::IsRoute(probe)) {
                continue;
            }
            const std::string name =
                RouteCensus::MethodName(candidate.method) + " " + candidate.rule;
            routes.insert(name);
            if (probe.code == 401 || RouteCensus::FindPublicRoute(candidate)) {
                continue;
            }
            unexpected << "\n  " << name << " answered " << probe.code
                       << ": " << probe.body.substr(0, 120);
        }

        // The census must have seen the routes every app serves.
        EXPECT_TRUE(routes.count("GET /api/health")) << "the census missed /api/health";
        EXPECT_TRUE(routes.count("GET /api/get_db_schema"))
            << "the census missed /api/get_db_schema";

        EXPECT_TRUE(unexpected.str().empty())
            << "Signed out, these routes didn't answer 401. Make each one "
               "check sign-in, or add it to a public list with the reason:"
            << unexpected.str();

        // A public entry that no longer names a route is stale.
        for (const auto& route : RouteCensus::PublicRoutes()) {
            EXPECT_TRUE(routes.count(route.method + " " + route.rule))
                << "Public list entry isn't a route: "
                << route.method << " " << route.rule;
        }
    });

    Auth::ServerConfig::Shutdown();
}

}  // namespace
