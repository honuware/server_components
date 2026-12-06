#pragma once

#include <string>
#include <vector>

#include <crow.h>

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

}  // namespace RouteCensus
