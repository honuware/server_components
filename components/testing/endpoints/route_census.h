#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <crow.h>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"
#include "test/src/util/counting_transaction.h"
#include "util/secrets/secrets_helper.h"

class EndpointTestHelper;
class WebApp;

// Beta feedback 12.2: the route census. Every route a WebApp serves, so a test
// can send each one signed out and require a 401 unless the route is on a
// reviewed public list. A new endpoint is then private until someone says
// otherwise.
//
// Crow keeps its rule list private (Router::all_rules_), so the census reads
// the routing tree Crow prints at Debug level (App::debug_print) and rebuilds
// each path from it. The tree doesn't mark which nodes end a rule, so every
// node is a CANDIDATE; ProbeRoute sends one and IsRoute tells a real route
// from a path Crow doesn't know (Crow answers those 404 with an empty body,
// where an endpoint's own 404 carries an error body).
namespace RouteCensus {

struct Candidate {
    crow::HTTPMethod method = crow::HTTPMethod::Get;
    // The rule as registered, with Crow's parameter tags: "/api/row/<int>".
    std::string rule;
};

// Every method and path in the app's routing tree. Leaves the Crow log handler
// and level as InitializeLogging sets them.
std::vector<Candidate> ListCandidates(WebApp& webApp);

// Parses Crow's debug print (one message per line, as the log handler
// receives them). Split out so it can be tested on its own.
std::vector<Candidate> ParseRoutingTree(const std::vector<std::string>& lines);

// The rule with each parameter tag replaced by a value that parses: 1 for a
// number, "census" for a string or a path.
std::string ConcreteUrl(const std::string& rule);

struct Probe {
    int code = 0;
    std::string body;
};

// Sends the candidate signed out (no cookie), with an empty JSON object as
// the body for methods that carry one. Flushes the thread pool afterwards.
Probe ProbeRoute(WebApp& webApp, const Candidate& candidate);

// False for Crow's own "no such rule" answers (404 or 405 with an empty body).
bool IsRoute(const Probe& probe);

std::string MethodName(crow::HTTPMethod method);

// The reviewed list of routes that answer a signed-out caller with something
// other than 401. Each entry says why. honuware registers the framework's
// routes; an app registers its own from one of its test files, with a static
// PublicRouteRegistrar (honuware's tests are compiled into the app's test
// executable, so its census runs there against every route, the app's too).
struct PublicRoute {
    std::string method;  // "GET", "POST", ...
    std::string rule;    // as registered: "/api/site_info"
    std::string reason;
};

std::vector<PublicRoute>& PublicRoutes();

class PublicRouteRegistrar {
public:
    explicit PublicRouteRegistrar(std::vector<PublicRoute> routes);
};

// The public-list entry for a candidate, or nullptr.
const PublicRoute* FindPublicRoute(const Candidate& candidate);

// ---------------------------------------------------------------------------
// The permission matrix (Better using Claude for Agentic development, 6b.1).
//
// The census above asks one question of each route: what does a signed-out
// caller get? The matrix asks it for every kind of caller. Each route has a
// row saying what each caller should get, and the census sends the route as
// each of them and compares:
//   signed out  - no session;
//   member      - signed in, no roles;
//   staff       - the app's staff role (CallerRoles::staffRoles);
//   admin       - the app's admin role (CallerRoles::adminRoles);
//   another member's ids - for a route that names a member's own row, a
//                  member sends the address of a row a second member owns.
// A route with no row fails the census, as an unlisted public route does, and
// so does every wrong answer, named by route and caller. Rows are registered
// like the public list: honuware's for the framework's routes, each app's from
// one of its test files.
// ---------------------------------------------------------------------------

// What a caller should get from a route.
enum class Answer {
    Allowed,        // past the gate: anything but 401 and 403 (a 400 for the
                    // census's empty body, a 404 for its made-up id 1, ...)
    SignIn,         // 401
    Forbidden,      // 403
    NotFound,       // 404: someone else's row is "no such row"
    NotApplicable,  // only for "another member's ids", on a route that
                    // names no member's own row
};

std::string AnswerName(Answer answer);

// Whether an answer with this status code is what the row expects.
bool AnswerMatches(Answer expected, int code);

// The four callers every route is sent as.
struct Access {
    Answer signedOut = Answer::SignIn;
    Answer member = Answer::Allowed;
    Answer staff = Answer::Allowed;
    Answer admin = Answer::Allowed;
};

// The usual shapes. Anything else is written out: Access{ ... }.
inline constexpr Access kPublicAccess{
    Answer::Allowed, Answer::Allowed, Answer::Allowed, Answer::Allowed };
inline constexpr Access kSignedInAccess{
    Answer::SignIn, Answer::Allowed, Answer::Allowed, Answer::Allowed };
inline constexpr Access kStaffAccess{
    Answer::SignIn, Answer::Forbidden, Answer::Allowed, Answer::Allowed };
inline constexpr Access kAdminAccess{
    Answer::SignIn, Answer::Forbidden, Answer::Forbidden, Answer::Allowed };

// A request that names a row the owner holds.
struct OwnedRequest {
    std::string url;          // "/api/purchases/42"
    std::string body = "{}";  // for methods that carry one
};

// What an OwnedRowFactory may use to make the owner's row.
struct OwnedRowContext {
    Transaction& transaction;
    EndpointTestHelper& endpointHelper;
    int64_t ownerPersonId = 0;
    // The member who sends the owner's address; the factory may need to keep
    // them out of the row (a seat on a membership, an invitation).
    int64_t memberPersonId = 0;
};

// Makes a row the owner holds and returns the address that names it. Runs
// inside a savepoint the census rolls back, so it may add whatever it needs.
using OwnedRowFactory = std::function<OwnedRequest(OwnedRowContext&)>;

struct MatrixRow {
    std::string method;  // "GET", "POST", ...
    std::string rule;    // as registered: "/api/purchases/<int>"
    Access access;
    // NotApplicable, or what a member gets for the owner's row: NotFound or
    // Forbidden. Anything but NotApplicable needs ownedRow; the census also
    // sends the owner's own request and requires it to get past the gate
    // (not 401, 403 or 404), so a factory whose row doesn't exist can't make
    // the member's 404 pass by accident.
    Answer otherMembersIds = Answer::NotApplicable;
    OwnedRowFactory ownedRow;
    // What the census sends as each caller, when the made-up address
    // (ConcreteUrl) or the empty body is refused before the route's gate
    // (add_item's "table_name not found"), so the gate is what answers.
    // Empty: the made-up ones.
    std::string probeUrl;
    std::string probeBody;
    // Why, when the row is anything but obvious.
    std::string note;
    // A route that answers WRONG today, and what's wrong with it. The row
    // still says what each caller SHOULD get; the census expects it to fail
    // and stays quiet, and fails instead once the route answers right, so
    // the mark comes off with the fix. Never a way to make a failure pass.
    std::string knownBug;
};

// Short ways to write the usual rows.
MatrixRow Row(std::string method, std::string rule, Access access, std::string note = {});
MatrixRow ProbedRow(
    std::string method, std::string rule, Access access,
    std::string probeUrl, std::string probeBody, std::string note = {});
MatrixRow OwnedRow(
    std::string method, std::string rule, Access access,
    Answer otherMembersIds, OwnedRowFactory ownedRow, std::string note = {});
// The row, marked as a known bug (MatrixRow::knownBug).
MatrixRow KnownBug(MatrixRow row, std::string whatIsWrong);

std::vector<MatrixRow>& MatrixRows();

class MatrixRowRegistrar {
public:
    explicit MatrixRowRegistrar(std::vector<MatrixRow> rows);
};

const MatrixRow* FindMatrixRow(const std::vector<MatrixRow>& rows, const Candidate& candidate);

// How the census makes its callers. `seed` creates the roles and permissions a
// real site has (the framework's and the app's seed functions, run in the
// census's transaction), and the staff and admin callers hold the roles named
// here. The framework's default seeds PopulateFrameworkTables, gives "admin"
// to the admin and a test role holding staff_access to staff; an app replaces
// it with a CallerRolesRegistrar naming its own seed and roles.
using CallerSeed = std::function<void(Transaction&, DatabaseHelper, DbSchema::DatabaseInfo)>;

struct CallerRoles {
    CallerSeed seed;
    std::vector<std::string> staffRoles;
    std::vector<std::string> adminRoles;
};

CallerRoles& RegisteredCallerRoles();

class CallerRolesRegistrar {
public:
    explicit CallerRolesRegistrar(CallerRoles roles);
};

// The census's people, made once per run in its transaction.
struct Callers {
    int64_t memberId = 0;
    int64_t staffId = 0;
    int64_t adminId = 0;
    int64_t ownerId = 0;
    std::string memberEmail;
    std::string staffEmail;
    std::string adminEmail;
    std::string ownerEmail;
};

Callers MakeCallers(
    Transaction& transaction, EndpointTestHelper& endpointHelper, const CallerRoles& roles);

// Runs every route in `routes` (signed-out census candidates that are real
// routes) against `rows`. Returns one line per problem: a route with no row,
// a row whose answer was wrong (route, caller, expected, got, the body's
// start), an owner who couldn't reach their own row. Each request runs in a
// savepoint that is rolled back, so one route's writes never reach the next.
std::vector<std::string> RunMatrix(
    Transaction& transaction,
    EndpointTestHelper& endpointHelper,
    const Callers& callers,
    const std::vector<Candidate>& routes,
    const std::vector<MatrixRow>& rows);

// The routes a census runs: every candidate that answers as a route when sent
// signed out (each probe in a savepoint), HEAD and OPTIONS left out.
std::vector<Candidate> ListRoutes(WebApp& webApp, Transaction& transaction);

// ---------------------------------------------------------------------------
// Two sites (Better using Claude for Agentic development, 6d.4 / D19.5.5).
//
// Each site has its own database (Model C), so one site's request can only
// reach another site's data through code that picks the wrong database: the
// deployment's own provider instead of the request's site's, a cache keyed
// without the site, a lookup that goes to a site by name. The two-site census
// sets up a second site on a second real database (test_honuware_tenant_b,
// on the same Postgres) with its own people, roles and settings, counts the
// statements each request runs on each database, and sends every route:
//   * as each site's own member and admin, to their own site: nothing may
//     run on the other site's database, and the answer may not carry the
//     other site's name or its people's addresses;
//   * as the first site's member and admin, with the second site's
//     X-Honuware-Site header: the second site doesn't know their session,
//     so they get what a signed-out caller gets, and nothing may run on the
//     first site's database;
//   * for a route that names a member's own row: the second site's owner's
//     row, asked for by the first site's member on the first site. Nothing
//     may run on the second site's database.
// ---------------------------------------------------------------------------

inline constexpr std::string_view kFirstSiteKey = "census-site-a";
inline constexpr std::string_view kSecondSiteKey = "census-site-b";
// A base name: the test support appends the platform, as for the first.
inline constexpr std::string_view kSecondSiteDatabase = "test_honuware_tenant_b";

struct Site {
    std::string siteKey;
    // The studio name its pages show. No other site's answer may carry it.
    std::string name;
    // Every caller's address on this site ends with it: private to the site.
    std::string emailDomain;
    Transaction* transaction = nullptr;  // counts into `statements`
    StatementLog* statements = nullptr;
    std::optional<DatabaseHelper> databaseHelper;
    Secrets::SecretsHelperPtr secrets;
    Callers callers;
};

// What one request did on each site's database.
struct SiteRequest {
    Probe probe;
    std::vector<std::string> firstSiteStatements;
    std::vector<std::string> secondSiteStatements;
};

class TwoSites {
public:
    // Sets up both sites (the first on the test database, the second on its
    // own), runs `body`, and rolls both back.
    static void Run(const std::function<void(TwoSites&)>& body);

    EndpointTestHelper& GetEndpointHelper() { return endpointHelper_; }
    Site& First() { return first_; }
    Site& Second() { return second_; }

    // Sends one request with `siteHeader` as X-Honuware-Site, signed in as
    // `email` on `signInSite` (nullptr: signed out). Both sites' changes are
    // rolled back afterwards.
    SiteRequest Send(
        const Site* signInSite, const std::string& email, std::string_view siteHeader,
        crow::HTTPMethod method, const std::string& url, const std::string& body = "{}");

    // Runs `work` with a savepoint on each site's transaction, rolled back.
    void InSavepoints(const std::function<void()>& work);

private:
    TwoSites(EndpointTestHelper& endpointHelper, Site first, Site second);
    EndpointTestHelper& endpointHelper_;
    Site first_;
    Site second_;
};

// The cross-site census over `routes` (see above). A route with no row is
// skipped: the one-site matrix reports it. Returns one line per problem.
std::vector<std::string> RunTwoSiteMatrix(
    TwoSites& sites, const std::vector<Candidate>& routes, const std::vector<MatrixRow>& rows);

// Routes that run on every site's database on purpose, each with why (the
// health check probes them all). The two-site census doesn't count their
// statements on the other site; it still checks their answers.
std::vector<PublicRoute>& EverySiteRoutes();

class EverySiteRouteRegistrar {
public:
    explicit EverySiteRouteRegistrar(std::vector<PublicRoute> routes);
};

}  // namespace RouteCensus
