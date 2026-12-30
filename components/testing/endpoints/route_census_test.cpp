#include "route_census.h"

#include <algorithm>
#include <atomic>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/auth/server_config.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/permissions.h"
#include "endpoint_test_helper.h"
#include "endpoints/endpoint_auth_helper.h"
#include "test/src/util/database_test_helper.h"
#include "util/error_response.h"
#include "util/json_value.h"
#include "util/thread_pool.h"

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
    { "GET", "/api/payment_config", "The card form's public ids and script address: the browser needs them before anyone signs in, and no secret is in them." },
    { "GET", "/robots.txt", "What crawlers may read: for search engines, signed out by nature." },
    { "GET", "/sitemap.xml", "The public pages' addresses, for search engines." },
    { "GET", "/manifest.webmanifest", "The site's name, colours and icons, for Add to Home Screen: read by the browser before anyone signs in." },
    { "GET", "/api/site_icon/<int>", "The site's logo as a home-screen icon, which the manifest names." },
    { "POST", "/api/login", "Signing in." },
    { "POST", "/api/logout", "Signing out answers the same whether or not you were signed in." },
    { "POST", "/api/register", "Creating an account." },
    { "POST", "/api/remember", "Signing back in from the remember-me cookie." },
    { "POST", "/api/verify", "Activating an account from its emailed code." },
    { "POST", "/api/forgot_password", "Asking for a reset link; answers the same for every address." },
    { "GET", "/api/password_rules", "The rules for a new password, which the sign-up and reset pages show before anyone signs in." },
    { "POST", "/api/reset_password", "Setting a new password from the emailed link." },
    { "POST", "/api/confirm_email_change", "Confirming a new email address from the link mailed to it, maybe on another device: the link's secret is the credential." },
    { "POST", "/api/stripe/webhook", "Stripe's servers call it with no session; the Stripe-Signature on the body is the credential." },
    { "GET", "/api/external_sign_in/providers", "Which of Google and Microsoft the site offers, for the Sign In page's buttons." },
    { "GET", "/api/external_sign_in/bind", "Ties a sign-in to this browser before it starts: the person isn't signed in yet." },
    { "GET", "/api/external_sign_in/start", "Off to Google or Microsoft: the person has no account yet, or isn't signed in." },
    { "GET", "/api/external_sign_in/return", "Back from Google or Microsoft: the provider's code and our state cookie are the credentials." },
    { "POST", "/api/external_sign_in/finish", "Swapping the one-time code for a session: the code is the credential." },
    { "GET", "/api/stand_in_idp/keys", "The stand-in provider's keys: 404 unless a test or walkthrough registered one." },
    { "GET", "/api/stand_in_idp/<string>/authorize", "The stand-in provider's sign-in page: 404 unless registered." },
    { "GET", "/api/stand_in_idp/<string>/complete", "The stand-in provider's sign-in submit: 404 unless registered." },
    { "POST", "/api/stand_in_idp/<string>/token", "The stand-in provider's code swap: 404 unless registered." },
    { "POST", "/api/paypal/webhook", "PayPal's servers call it with no session; PayPal itself says whether the event is genuine before we act on it." },
    { "POST", "/api/authorize_net/webhook", "Authorize.Net's servers call it with no session; the X-ANET-Signature on the body is the credential." },
    { "GET", "/api/me", "Says whether you are signed in." },
    { "GET", "/api/visitor_assistant/status", "The visitors' helpdesk: says whether it's available, and nothing more while the studio has it off." },
    { "GET", "/api/visitor_assistant/routes", "The visitors' helpdesk: the public pages it can open. 403 while it's off." },
    { "GET", "/api/visitor_assistant/conversations/<int>", "The visitors' helpdesk: the signed cookie is the credential, for that visitor's conversation only." },
    { "POST", "/api/visitor_assistant/notice", "The visitors' helpdesk: pressing Got it, which gives the browser its cookie. 403 while it's off." },
    { "POST", "/api/visitor_assistant/conversations", "The visitors' helpdesk: the signed cookie is the credential." },
    { "POST", "/api/visitor_assistant/messages", "The visitors' helpdesk: the signed cookie is the credential, for that visitor's conversation only." },
    { "POST", "/api/visitor_assistant/feedback", "The visitors' helpdesk: the signed cookie is the credential, for a reply to that visitor only." },
    { "POST", "/api/visitor_assistant/end", "The visitors' helpdesk: ends that browser's own conversations." },
    { "POST", "/api/support/sign_in", "Swapping a support link's one-time token for a session: the token is the credential." },
    { "GET", "/api/get_table_rows/<string>", "The generic read: signed out, only the public tables." },
    { "GET", "/api/account_activation/<string>/<string>", "The emailed activation link: the token in the address is the credential." },
    { "GET", "/api/test_tenant_echo", "Test-only: registered by honuware's tenancy tests, never by an app." },
    { "POST", "/api/get_filtered_table_rows", "The generic read: signed out, only the public tables." },
    { "POST", "/api/get_row_by_values", "The generic read: signed out, only the public tables." },
    { "POST", "/api/get_fk_options", "The generic read: signed out, only the public tables." },
    { "POST", "/api/resolve_fk_display", "The generic read: signed out, only the public tables." },
});

// The framework's permission matrix rows (6b.1): what each caller gets from
// each framework route. Reviewed route by route, not copied from what the
// routes answer. An app adds its own rows the same way.
//
// The generic reads (get_table_rows and its kin) let every caller past the
// sign-in gate and then judge the table: a table the caller can't read is a
// 400 "not an allowed table", which the matrix counts as Allowed. Which
// tables each caller reads is the allowed-table tests' job, not the matrix's.
using RouteCensus::Answer;
using RouteCensus::ProbedRow;
using RouteCensus::Row;
using RouteCensus::kAdminAccess;
using RouteCensus::kPublicAccess;
using RouteCensus::kSignedInAccess;

constexpr RouteCensus::Access kSignInForEveryone{
    Answer::SignIn, Answer::SignIn, Answer::SignIn, Answer::SignIn };
// Signed in, and refused all the same: the census's programs install no assistant.
constexpr RouteCensus::Access kAssistantOff{
    Answer::SignIn, Answer::Forbidden, Answer::Forbidden, Answer::Forbidden };
// The visitors' helpdesk, off for the same reason: refused whoever asks.
constexpr RouteCensus::Access kVisitorAssistantOff{
    Answer::Forbidden, Answer::Forbidden, Answer::Forbidden, Answer::Forbidden };
constexpr RouteCensus::Access kPlatformSiteOnly{
    Answer::SignIn, Answer::Forbidden, Answer::Forbidden, Answer::Forbidden };
constexpr RouteCensus::Access kDeveloperAccess{
    Answer::SignIn, Answer::Forbidden, Answer::Forbidden, Answer::Forbidden };

const RouteCensus::MatrixRowRegistrar g_frameworkMatrixRows({
    // Public: the same list as above, and what a page needs before sign-in.
    Row("GET", "/api/health", kPublicAccess),
    Row("GET", "/api/site_info", kPublicAccess),
    Row("GET", "/api/site_asset/<string>", kPublicAccess),
    Row("GET", "/api/site_font_face/<int>", kPublicAccess),
    Row("GET", "/api/public_photo/<string>/<int>/<int>/<int>", kPublicAccess),
    Row("GET", "/api/page_head", kPublicAccess),
    Row("GET", "/api/payment_config", kPublicAccess),
    Row("GET", "/robots.txt", kPublicAccess),
    Row("GET", "/sitemap.xml", kPublicAccess),
    Row("GET", "/manifest.webmanifest", kPublicAccess),
    Row("GET", "/api/site_icon/<int>", kPublicAccess),
    Row("GET", "/api/account_activation/<string>/<string>", kPublicAccess),
    Row("GET", "/api/test_tenant_echo", kPublicAccess, "Test-only route."),
    Row("POST", "/api/register", kPublicAccess),
    Row("POST", "/api/verify", kPublicAccess),
    Row("POST", "/api/logout", kPublicAccess),
    Row("POST", "/api/forgot_password", kPublicAccess),
    Row("GET", "/api/password_rules", kPublicAccess),
    Row("POST", "/api/reset_password", kPublicAccess),
    Row("POST", "/api/confirm_email_change", kPublicAccess),
    Row("POST", "/api/stripe/webhook", kPublicAccess, "Signature-checked: an unsigned body is a 400."),
    Row("GET", "/api/external_sign_in/providers", kPublicAccess),
    Row("GET", "/api/external_sign_in/bind", kPublicAccess),
    Row("GET", "/api/external_sign_in/start", kPublicAccess, "No provider or site: refused."),
    Row("GET", "/api/external_sign_in/return", kPublicAccess, "No state cookie: refused."),
    Row("POST", "/api/external_sign_in/finish", kPublicAccess, "Empty body: refused."),
    Row("GET", "/api/stand_in_idp/keys", kPublicAccess, "404 with no stand-in."),
    Row("GET", "/api/stand_in_idp/<string>/authorize", kPublicAccess, "404 with no stand-in."),
    Row("GET", "/api/stand_in_idp/<string>/complete", kPublicAccess, "404 with no stand-in."),
    Row("POST", "/api/stand_in_idp/<string>/token", kPublicAccess, "404 with no stand-in."),
    Row("POST", "/api/paypal/webhook", kPublicAccess, "PayPal-verified: an event PayPal won't vouch for is a 400."),
    Row("POST", "/api/authorize_net/webhook", kPublicAccess, "Signature-checked: an unsigned body is a 400."),
    Row("POST", "/api/get_filtered_table_rows", kPublicAccess, "Generic read; the table decides."),
    Row("POST", "/api/get_row_by_values", kPublicAccess, "Generic read; the table decides."),
    Row("POST", "/api/get_fk_options", kPublicAccess, "Generic read; the table decides."),
    Row("POST", "/api/resolve_fk_display", kPublicAccess, "Generic read; the table decides."),
    // Signing in: the census's empty body is wrong credentials, and its
    // callers have no remember-me cookie, so everyone gets 401.
    Row("POST", "/api/login", kSignInForEveryone, "Empty body: wrong credentials."),
    Row("POST", "/api/remember", kSignInForEveryone, "No remember-me cookie."),

    // Signed in: your own account, and the generic reads (the table decides).
    Row("GET", "/api/me", kSignedInAccess, "Public, but answers 401 to say you're signed out."),
    Row("POST", "/api/get_user_info", kSignedInAccess),
    Row("POST", "/api/set_user_info", kSignedInAccess),
    Row("POST", "/api/update_user_password", kSignedInAccess),
    Row("GET", "/api/external_logins", kSignedInAccess, "Your own linked sign-ins."),
    Row("POST", "/api/external_logins/remove", kSignedInAccess, "Your own linked sign-ins."),
    Row("POST", "/api/upload_user_photo/<string>", kSignedInAccess, "Your own photo."),
    Row("GET", "/api/image_upload_limit", kSignedInAccess),
    Row("GET", "/api/get_table_rows/<string>", kSignedInAccess,
        "Signed out reads only public tables; the census's made-up table is none."),
    Row("GET", "/api/get_row/<string>/<string>/<string>", kSignedInAccess),
    Row("GET", "/api/get_rows_by_column/<string>/<string>/<int>/<int>/<int>", kSignedInAccess),
    Row("GET", "/api/has_photo/<string>/<int>", kSignedInAccess),
    Row("GET", "/api/get_photo/<string>/<int>", kSignedInAccess),
    Row("GET", "/api/get_scaled_photo/<string>/<int>/<int>/<int>", kSignedInAccess),

    // The assistant: your own conversations, once the studio switches it on for
    // your group. Nobody's group is on here, so only the status answers;
    // assistant_test covers each group's switch and other people's rows.
    Row("GET", "/api/assistant/status", kSignedInAccess, "Says whether it's available."),
    Row("POST", "/api/assistant/notice", kAssistantOff, "Your own answer to the notice."),
    Row("GET", "/api/assistant/routes", kAssistantOff, "The pages you may open."),
    Row("POST", "/api/assistant/conversations", kAssistantOff),
    Row("GET", "/api/assistant/conversations/<int>", kAssistantOff, "Your own only."),
    Row("POST", "/api/assistant/conversations/<int>/messages", kAssistantOff, "Your own only."),
    Row("POST", "/api/assistant/actions/<int>/confirm", kAssistantOff, "Your own only."),
    Row("POST", "/api/assistant/actions/<int>/cancel", kAssistantOff, "Your own only."),
    Row("POST", "/api/assistant/messages/<int>/feedback", kAssistantOff, "Your own only."),

    // Manage > Helpdesk, and the platform team's queue. They answer with no
    // assistant installed. Staff may write to the platform team too, but which
    // permissions make someone staff comes with the assistant, so here only an
    // admin may; platform_requests_test covers staff, and the platform's own site.
    Row("GET", "/api/assistant/usage", kAdminAccess),
    Row("PUT", "/api/assistant/extra_charge_limit", kAdminAccess),
    Row("GET", "/api/assistant/flagged", kAdminAccess, "Only while the studio shares them."),
    Row("GET", "/api/assistant/flagged/<int>", kAdminAccess, "Only while the studio shares them."),
    Row("GET", "/api/assistant/troubled", kAdminAccess, "No words, and nobody's name."),
    Row("GET", "/api/assistant/troubled/<int>", kAdminAccess,
        "Their own, or a flagged one while the studio shares them."),
    Row("POST", "/api/assistant/platform_requests", kAdminAccess, "The studio's staff and admins."),
    Row("GET", "/api/assistant/platform_requests", kAdminAccess, "The studio's own only."),
    Row("GET", "/api/platform/requests", kAdminAccess, "The platform's own site only."),
    Row("POST", "/api/platform/requests/<int>/reply", kAdminAccess, "The platform's own site only."),
    Row("POST", "/api/platform/requests/<int>/approve", kAdminAccess, "The platform's own site only."),
    Row("POST", "/api/platform/requests/<int>/decline", kAdminAccess, "The platform's own site only."),
    // The console: refused to everyone here, as the census runs on no platform site.
    // console_operator_test.cpp is every route there, as each caller.
    Row("GET", "/api/platform/console", kPlatformSiteOnly),
    Row("POST", "/api/platform/console/start", kPlatformSiteOnly),
    Row("POST", "/api/platform/console/confirm", kPlatformSiteOnly),
    Row("POST", "/api/platform/console/check", kPlatformSiteOnly),
    Row("POST", "/api/platform/console/recovery_codes", kPlatformSiteOnly),
    Row("POST", "/api/platform/support_sign_ins", kPlatformSiteOnly),
    Row("POST", "/api/admin/site_daily_totals", kPlatformSiteOnly, "The scheduler's, there."),
    Row("POST", "/api/support/sign_in", kPublicAccess, "Empty body: no such link."),
    Row("GET", "/api/support/visits", kAdminAccess, "The site's own record of support."),

    // The visitors' helpdesk: for nobody signed in, whatever they hold.
    Row("GET", "/api/visitor_assistant/status", kPublicAccess, "Says whether it's available."),
    Row("GET", "/api/visitor_assistant/routes", kVisitorAssistantOff),
    Row("GET", "/api/visitor_assistant/conversations/<int>", kVisitorAssistantOff, "The cookie's own only."),
    Row("POST", "/api/visitor_assistant/notice", kVisitorAssistantOff),
    Row("POST", "/api/visitor_assistant/conversations", kVisitorAssistantOff),
    Row("POST", "/api/visitor_assistant/messages", kVisitorAssistantOff, "The cookie's own only."),
    Row("POST", "/api/visitor_assistant/feedback", kVisitorAssistantOff, "The cookie's own only."),
    Row("POST", "/api/visitor_assistant/end", kVisitorAssistantOff, "The cookie's own only."),

    // The generic writes: write access to the table first, so they're sent
    // naming people, which only an admin may change.
    ProbedRow("POST", "/api/add_item", kAdminAccess, "",
        R"({"table_name":"people","value":{}})"),
    ProbedRow("POST", "/api/add_item_fetch_primary_key", kAdminAccess, "",
        R"({"table_name":"people","value":{}})"),
    ProbedRow("POST", "/api/update_item", kAdminAccess, "",
        R"({"table_name":"people","value":{},"column_name":"id","column_value":"1"})"),
    Row("POST", "/api/delete_item/<string>/<string>/<string>", kAdminAccess),
    ProbedRow("POST", "/api/upload_photo/<string>/<int>/<string>", kAdminAccess,
        "/api/upload_photo/people/1/jpeg", "not an image",
        "An empty body is refused before the gate."),
    Row("POST", "/api/delete_photo/<string>/<int>", kAdminAccess),

    // Admin: the site's look, upload settings, and the scheduled jobs.
    Row("GET", "/api/manage/site_theme", kAdminAccess),
    Row("PUT", "/api/manage/site_theme", kAdminAccess),
    Row("GET", "/api/manage/site_theme_bundle", kAdminAccess),
    Row("POST", "/api/manage/site_theme_bundle", kAdminAccess),
    Row("POST", "/api/manage/site_theme_bundle/validate", kAdminAccess),
    Row("GET", "/api/manage/site_fonts", kAdminAccess),
    Row("PUT", "/api/manage/site_fonts", kAdminAccess),
    Row("POST", "/api/manage/site_font_face/<int>/<int>/<string>", kAdminAccess),
    Row("DELETE", "/api/manage/site_font_face/<int>", kAdminAccess),
    Row("POST", "/api/manage/merge_people/preview", kAdminAccess),
    Row("POST", "/api/manage/merge_people", kAdminAccess),
    Row("GET", "/api/admin/image_upload_settings", kAdminAccess),
    Row("PUT", "/api/admin/image_upload_settings", kAdminAccess),
    Row("POST", "/api/admin/cleanup_expired_tokens", kAdminAccess),
    Row("POST", "/api/admin/cleanup_login_attempts", kAdminAccess),
    Row("POST", "/api/admin/cleanup_scaled_photos", kAdminAccess),
    Row("POST", "/api/admin/cleanup_idempotency_keys", kAdminAccess),
    Row("POST", "/api/admin/notify_admin_alerts", kAdminAccess),
    Row("POST", "/api/admin/assistant_retention", kAdminAccess),

    // Developer: the schema is for Manage Data (manage_data), which an
    // admin doesn't hold. The census has no developer caller.
    Row("GET", "/api/get_db_schema", kDeveloperAccess, "manage_data only."),
});

// Routes that run on every site's database on purpose (6d.4).
const RouteCensus::EverySiteRouteRegistrar g_frameworkEverySiteRoutes({
    { "GET", "/api/health", "Probes the deployment's own database and every site's connection." },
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

// ---- The permission matrix (6b.1) -----------------------------------------

// Planted routes, for the matrix's own tests. They are in every test WebApp
// (a RoutingBase registers for all of them), but answer like a path Crow
// doesn't know (404, empty body) until a test turns them on, so the real
// census skips them.
std::atomic<bool> g_plantedRoutesOn{ false };

struct PlantedRoutesOn {
    PlantedRoutesOn() { g_plantedRoutesOn = true; }
    ~PlantedRoutesOn() { g_plantedRoutesOn = false; }
};

enum class Planted {
    NoRow, AdminLeak, Admin, AdminAfterQuery, Owned, OwnedLeak, CrossSite, GlobalProvider };

// CrossSite's leak: the person `id` read from the SECOND site's database,
// whichever site the request is for.
std::string SecondSitePersonEmail(WebApp& webApp, int64_t id) {
    auto context = webApp.GetTenantResolver()->Resolve(RouteCensus::kSecondSiteKey);
    if (!context.has_value()) {
        return "";
    }
    auto resources = webApp.GetTenantResourceRegistry()->GetOrCreate(*context);
    std::string email;
    resources->transactionProvider->RunInTransaction([&](Transaction& transaction) {
        email = transaction.RunSqlStatementReturningOneValue(
            "SELECT email FROM people WHERE id = " + std::to_string(id));
    });
    return email;
}

void HandlePlanted(
    WebApp* webApp, const crow::request& req, crow::response& resp,
    Planted kind, int64_t id) {
    if (!g_plantedRoutesOn) {
        resp.code = 404;
        resp.end();
        return;
    }
    // Like many real routes: the request is checked before the gate.
    if (kind == Planted::AdminAfterQuery && req.url_params.get("from") == nullptr) {
        resp = ErrorResponse::BadRequest("from is required");
        resp.end();
        return;
    }
    try {
        if (kind == Planted::GlobalProvider) {
            // The leak: the deployment's own database, not the request's site's.
            webApp->GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
                transaction.RunSqlStatementReturningOneValue("SELECT 1");
            });
            resp.code = 200;
            resp.write("{}");
            resp.end();
            return;
        }
        EndpointAuthHelper auth(*webApp, req, resp);
        auth.Initialize();
        auth.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
            if (!auth.GetSession().IsLoggedIn()) {
                resp = ErrorResponse::NotAuthenticated("Sign in first.");
                return;
            }
            if ((kind == Planted::Admin || kind == Planted::AdminAfterQuery)
                && !auth.RequirePermission(transaction, DbSchema::kPermissionAdminPortal, resp)) {
                return;
            }
            if (kind == Planted::Owned && id != auth.GetSession().GetPersonId()) {
                resp = ErrorResponse::NotFound("No such row.");
                return;
            }
            if (kind == Planted::CrossSite) {
                resp.code = 200;
                resp.write(Json::Value(Json::JsonObject{
                    { "email", SecondSitePersonEmail(*webApp, id) } }).ToString());
                return;
            }
            resp.code = 200;
            resp.write("{}");
        });
    } catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class PlantedRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/no_row")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePlanted(webApp, req, resp, Planted::NoRow, 0);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/admin_leak")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePlanted(webApp, req, resp, Planted::AdminLeak, 0);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/admin")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePlanted(webApp, req, resp, Planted::Admin, 0);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/admin_after_query")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePlanted(webApp, req, resp, Planted::AdminAfterQuery, 0);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/owned/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    HandlePlanted(webApp, req, resp, Planted::Owned, id);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/owned_leak/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    HandlePlanted(webApp, req, resp, Planted::OwnedLeak, id);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/cross_site/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    HandlePlanted(webApp, req, resp, Planted::CrossSite, id);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/census_planted/global_provider")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandlePlanted(webApp, req, resp, Planted::GlobalProvider, 0);
                });
    }
} g_plantedRouting;

// The owner's "row" on the planted owned routes is their own person id.
RouteCensus::OwnedRowFactory OwnedUrl(const std::string& prefix) {
    return [prefix](RouteCensus::OwnedRowContext& context) {
        return RouteCensus::OwnedRequest{ prefix + std::to_string(context.ownerPersonId) };
    };
}

const std::vector<RouteCensus::MatrixRow> kCorrectPlantedRows = {
    { "GET", "/api/census_planted/no_row", RouteCensus::kSignedInAccess },
    { "GET", "/api/census_planted/admin", RouteCensus::kAdminAccess },
    // The made-up request is refused before the gate; the probe reaches it.
    RouteCensus::ProbedRow("GET", "/api/census_planted/admin_after_query", RouteCensus::kAdminAccess,
        "/api/census_planted/admin_after_query?from=1", ""),
    { "GET", "/api/census_planted/owned/<int>", RouteCensus::kSignedInAccess,
      RouteCensus::Answer::NotFound, OwnedUrl("/api/census_planted/owned/") },
};

// Runs the matrix over the planted routes named, with the rows given.
std::vector<std::string> RunPlanted(
    const std::vector<std::string>& rules, const std::vector<RouteCensus::MatrixRow>& rows) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    PlantedRoutesOn on;
    std::vector<std::string> problems;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RouteCensusPlanted", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const RouteCensus::Callers callers = RouteCensus::MakeCallers(
            transaction, endpointHelper, RouteCensus::RegisteredCallerRoles());
        std::vector<RouteCensus::Candidate> routes;
        for (const std::string& rule : rules) {
            routes.push_back(Get(rule));
        }
        problems = RouteCensus::RunMatrix(transaction, endpointHelper, callers, routes, rows);
    });
    Auth::ServerConfig::Shutdown();
    return problems;
}

std::string Joined(const std::vector<std::string>& problems) {
    std::string text;
    for (const std::string& problem : problems) {
        text += "\n  " + problem;
    }
    return text;
}

TEST(RouteCensusMatrixTest, AnswerMatchesEachExpectation) {
    using RouteCensus::Answer;
    EXPECT_TRUE(RouteCensus::AnswerMatches(Answer::Allowed, 200));
    EXPECT_TRUE(RouteCensus::AnswerMatches(Answer::Allowed, 400));
    EXPECT_TRUE(RouteCensus::AnswerMatches(Answer::Allowed, 404));
    EXPECT_FALSE(RouteCensus::AnswerMatches(Answer::Allowed, 401));
    EXPECT_FALSE(RouteCensus::AnswerMatches(Answer::Allowed, 403));
    EXPECT_TRUE(RouteCensus::AnswerMatches(Answer::SignIn, 401));
    EXPECT_FALSE(RouteCensus::AnswerMatches(Answer::SignIn, 200));
    EXPECT_TRUE(RouteCensus::AnswerMatches(Answer::Forbidden, 403));
    EXPECT_FALSE(RouteCensus::AnswerMatches(Answer::Forbidden, 404));
    EXPECT_TRUE(RouteCensus::AnswerMatches(Answer::NotFound, 404));
    EXPECT_FALSE(RouteCensus::AnswerMatches(Answer::NotFound, 200));
}

TEST(RouteCensusMatrixTest, FindMatrixRowMatchesMethodAndRule) {
    EXPECT_NE(RouteCensus::FindMatrixRow(kCorrectPlantedRows, Get("/api/census_planted/admin")), nullptr);
    EXPECT_EQ(RouteCensus::FindMatrixRow(kCorrectPlantedRows,
        RouteCensus::Candidate{ crow::HTTPMethod::Post, "/api/census_planted/admin" }), nullptr);
}

// C2: a route with no row fails the census, and the failure says what the
// route answers now, ready to check and paste.
TEST(RouteCensusMatrixTest, PlantedRouteWithNoRowFails) {
    const auto problems = RunPlanted({ "/api/census_planted/no_row" }, {});

    ASSERT_EQ(problems.size(), 1u) << Joined(problems);
    EXPECT_NE(problems[0].find("no matrix row: GET /api/census_planted/no_row"), std::string::npos)
        << problems[0];
    EXPECT_NE(problems[0].find("kSignedInAccess"), std::string::npos) << problems[0];
}

// C2: an admin route a member can reach fails, naming the route and callers.
TEST(RouteCensusMatrixTest, PlantedAdminRouteAMemberCanReachFails) {
    const auto problems = RunPlanted(
        { "/api/census_planted/admin_leak" },
        { { "GET", "/api/census_planted/admin_leak", RouteCensus::kAdminAccess } });

    const std::string text = Joined(problems);
    EXPECT_NE(text.find("GET /api/census_planted/admin_leak as member: expected Forbidden, got 200"),
              std::string::npos) << text;
    EXPECT_NE(text.find("GET /api/census_planted/admin_leak as staff: expected Forbidden, got 200"),
              std::string::npos) << text;
    EXPECT_EQ(problems.size(), 2u) << text;
}

// A member who can open another member's row fails.
TEST(RouteCensusMatrixTest, PlantedRouteShowingAnotherMembersRowFails) {
    const auto problems = RunPlanted(
        { "/api/census_planted/owned_leak/<int>" },
        { { "GET", "/api/census_planted/owned_leak/<int>", RouteCensus::kSignedInAccess,
            RouteCensus::Answer::NotFound, OwnedUrl("/api/census_planted/owned_leak/") } });

    ASSERT_EQ(problems.size(), 1u) << Joined(problems);
    EXPECT_NE(problems[0].find("as a member using another member's ids"), std::string::npos)
        << problems[0];
    EXPECT_NE(problems[0].find("expected NotFound, got 200"), std::string::npos) << problems[0];
}

// An owned-row probe whose owner can't reach the row proves nothing, so it
// fails too.
TEST(RouteCensusMatrixTest, OwnedRowTheOwnerCannotReachFails) {
    RouteCensus::OwnedRowFactory nobodysRow = [](RouteCensus::OwnedRowContext&) {
        return RouteCensus::OwnedRequest{ "/api/census_planted/owned/999999999" };
    };
    const auto problems = RunPlanted(
        { "/api/census_planted/owned/<int>" },
        { { "GET", "/api/census_planted/owned/<int>", RouteCensus::kSignedInAccess,
            RouteCensus::Answer::NotFound, nobodysRow } });

    ASSERT_EQ(problems.size(), 1u) << Joined(problems);
    EXPECT_NE(problems[0].find("as the row's owner"), std::string::npos) << problems[0];
}

// A route marked as a known bug keeps its right row and stays quiet while it
// answers wrong...
TEST(RouteCensusMatrixTest, KnownBugThatStillAnswersWrongIsQuiet) {
    const auto problems = RunPlanted(
        { "/api/census_planted/admin_leak" },
        { RouteCensus::KnownBug(
            Row("GET", "/api/census_planted/admin_leak", kAdminAccess),
            "Planted: lets a member in.") });

    EXPECT_TRUE(problems.empty()) << Joined(problems);
}

// ...and fails once it answers right, so the mark comes off with the fix.
TEST(RouteCensusMatrixTest, KnownBugThatAnswersRightFails) {
    const auto problems = RunPlanted(
        { "/api/census_planted/admin" },
        { RouteCensus::KnownBug(
            Row("GET", "/api/census_planted/admin", kAdminAccess), "Planted: fixed.") });

    ASSERT_EQ(problems.size(), 1u) << Joined(problems);
    EXPECT_NE(problems[0].find("take the mark off"), std::string::npos) << problems[0];
}

TEST(RouteCensusMatrixTest, RowThatIsNotARouteFails) {
    const auto problems = RunPlanted(
        {}, { { "GET", "/api/census_planted/gone", RouteCensus::kSignedInAccess } });

    ASSERT_EQ(problems.size(), 1u) << Joined(problems);
    EXPECT_NE(problems[0].find("matrix row isn't a route: GET /api/census_planted/gone"),
              std::string::npos) << problems[0];
}

// C2: with every planted route rowed correctly, the census passes.
TEST(RouteCensusMatrixTest, CorrectMatrixPasses) {
    const auto problems = RunPlanted(
        { "/api/census_planted/no_row", "/api/census_planted/admin",
          "/api/census_planted/admin_after_query",
          "/api/census_planted/owned/<int>" },
        kCorrectPlantedRows);

    EXPECT_TRUE(problems.empty()) << Joined(problems);
}

// The census itself, for every caller. Every route this executable serves
// (the framework's, and the app's when an app links these tests) is sent as
// each caller and must answer as its matrix row says. A new endpoint needs a
// row; the failure prints what the route answers now, to check and add.
TEST(RouteCensusMatrixTest, EveryRouteAnswersEachCallerAsItsRowSays) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RouteCensusMatrix", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& webApp = endpointHelper.GetWebApp();

        std::vector<RouteCensus::Candidate> routes;
        for (const auto& candidate : RouteCensus::ListCandidates(webApp)) {
            if (candidate.method == crow::HTTPMethod::Head
                || candidate.method == crow::HTTPMethod::Options) {
                continue;
            }
            transaction.RunSqlStatement("SAVEPOINT route_census_candidate");
            const auto probe = RouteCensus::ProbeRoute(webApp, candidate);
            transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT route_census_candidate");
            if (RouteCensus::IsRoute(probe)) {
                routes.push_back(candidate);
            }
        }
        ASSERT_FALSE(routes.empty()) << "Crow printed no routing tree";

        // A row a signed-out caller gets past is on a public list, with its
        // reason. (A public route may still answer 401: /api/me does.)
        for (const auto& row : RouteCensus::MatrixRows()) {
            if (row.access.signedOut == RouteCensus::Answer::SignIn) {
                continue;
            }
            const bool listedPublic = std::any_of(
                RouteCensus::PublicRoutes().begin(), RouteCensus::PublicRoutes().end(),
                [&](const RouteCensus::PublicRoute& route) {
                    return route.method == row.method && route.rule == row.rule;
                });
            EXPECT_TRUE(listedPublic) << row.method << " " << row.rule
                << ": its row lets a signed-out caller past, so it belongs on a public list";
        }

        const RouteCensus::Callers callers = RouteCensus::MakeCallers(
            transaction, endpointHelper, RouteCensus::RegisteredCallerRoles());
        const auto problems = RouteCensus::RunMatrix(
            transaction, endpointHelper, callers, routes, RouteCensus::MatrixRows());

        EXPECT_TRUE(problems.empty())
            << problems.size() << " problem(s). Fix the route, or (after checking "
               "what each caller SHOULD get) its matrix row:" << Joined(problems);
    });

    Auth::ServerConfig::Shutdown();
}

// ---- Two sites (6d.4) -------------------------------------------------------

// Runs the two-site census over the planted routes named, with the rows given.
std::vector<std::string> RunPlantedTwoSites(
    const std::vector<std::string>& rules, const std::vector<RouteCensus::MatrixRow>& rows) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    PlantedRoutesOn on;
    std::vector<std::string> problems;
    RouteCensus::TwoSites::Run([&](RouteCensus::TwoSites& sites) {
        std::vector<RouteCensus::Candidate> routes;
        for (const std::string& rule : rules) {
            routes.push_back(Get(rule));
        }
        problems = RouteCensus::RunTwoSiteMatrix(sites, routes, rows);
    });
    Auth::ServerConfig::Shutdown();
    return problems;
}

bool AnyProblemHas(const std::vector<std::string>& problems, std::initializer_list<std::string_view> parts) {
    return std::any_of(problems.begin(), problems.end(), [&](const std::string& problem) {
        return std::all_of(parts.begin(), parts.end(), [&](std::string_view part) {
            return problem.find(part) != std::string::npos;
        });
    });
}

// Routes that keep to the request's site pass.
TEST(RouteCensusTwoSiteTest, PlantedRoutesThatKeepToTheirSitePass) {
    const auto problems = RunPlantedTwoSites(
        { "/api/census_planted/no_row", "/api/census_planted/admin",
          "/api/census_planted/owned/<int>" },
        kCorrectPlantedRows);

    EXPECT_TRUE(problems.empty()) << Joined(problems);
}

// C1 (6d.4): a site-B row reachable from site A fails, by the statements it
// ran on B's database and by B's private data in A's answer.
TEST(RouteCensusTwoSiteTest, PlantedRouteReadingTheOtherSitesRowFails) {
    const auto problems = RunPlantedTwoSites(
        { "/api/census_planted/cross_site/<int>" },
        { RouteCensus::OwnedRow("GET", "/api/census_planted/cross_site/<int>",
            RouteCensus::kSignedInAccess, RouteCensus::Answer::NotFound,
            OwnedUrl("/api/census_planted/cross_site/")) });

    const std::string text = Joined(problems);
    EXPECT_TRUE(AnyProblemHas(problems,
        { "using Zebra Lotus Wellness's ids", "on Zebra Lotus Wellness's database" })) << text;
    EXPECT_TRUE(AnyProblemHas(problems,
        { "using Zebra Lotus Wellness's ids", "carries \"@site-b.example\"" })) << text;
}

// A route that uses the deployment's own database instead of the request's
// site's fails when the other site is asked.
TEST(RouteCensusTwoSiteTest, PlantedRouteOnTheDeploymentsDatabaseFails) {
    const auto problems = RunPlantedTwoSites(
        { "/api/census_planted/global_provider" },
        { Row("GET", "/api/census_planted/global_provider", kPublicAccess) });

    const std::string text = Joined(problems);
    EXPECT_TRUE(AnyProblemHas(problems,
        { "as Zebra Lotus Wellness's member", "on Census Site Alpha's database" })) << text;
    EXPECT_TRUE(AnyProblemHas(problems,
        { "with Zebra Lotus Wellness's header", "on Census Site Alpha's database" })) << text;
}

// A failed sign-in is counted on the site it was for: that is where the sign-in
// gate looks. (It went to the deployment's own database before 6d.4, so with
// two sites the gate counted nothing.)
TEST(RouteCensusTwoSiteTest, LoginAttemptIsRecordedOnItsOwnSite) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    RouteCensus::TwoSites::Run([&](RouteCensus::TwoSites& sites) {
        const RouteCensus::Site& second = sites.Second();
        const std::string body = Json::Value(Json::JsonObject{
            { "email", second.callers.memberEmail },
            { "password", "not-the-password" },
            { "remember", false } }).ToString();

        const RouteCensus::SiteRequest request = sites.Send(
            nullptr, "", second.siteKey, crow::HTTPMethod::Post, "/api/login", body);

        EXPECT_EQ(request.probe.code, 401) << request.probe.body;
        EXPECT_TRUE(request.firstSiteStatements.empty())
            << "the first: " << request.firstSiteStatements.front();
        EXPECT_TRUE(std::any_of(
            request.secondSiteStatements.begin(), request.secondSiteStatements.end(),
            [](const std::string& statement) {
                return statement.find("INSERT") != std::string::npos
                    && statement.find("login_attempts") != std::string::npos;
            }));
    });
    Auth::ServerConfig::Shutdown();
}

// The two-site census itself (6d.4, D19.5.5), over every route this executable
// serves: no route reaches the other site's database or shows its data, and a
// session from one site is a stranger on the other.
TEST(RouteCensusTwoSiteTest, NoRouteReachesTheOtherSite) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    RouteCensus::TwoSites::Run([&](RouteCensus::TwoSites& sites) {
        WebApp& webApp = sites.GetEndpointHelper().GetWebApp();
        const auto routes = RouteCensus::ListRoutes(webApp, *sites.First().transaction);
        ASSERT_FALSE(routes.empty()) << "Crow printed no routing tree";

        const auto problems = RouteCensus::RunTwoSiteMatrix(sites, routes, RouteCensus::MatrixRows());

        EXPECT_TRUE(problems.empty())
            << problems.size() << " problem(s). A route that reaches another site's "
               "database or data is a security bug:" << Joined(problems);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
