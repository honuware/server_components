#include "route_census.h"

#include <array>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/person.h"
#include "business_logic/create_framework_tables.h"
#include "db_schema/people.h"
#include "db_schema/permissions.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/role_permissions.h"
#include "sql_util/table_helpers/roles.h"
#include "util/logging.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace RouteCensus {
namespace {

// Collects the messages Crow logs at Debug while the routing tree prints.
class CaptureHandler : public crow::ILogHandler {
public:
    void log(const std::string& message, crow::LogLevel level) override {
        if (level != crow::LogLevel::Debug) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.push_back(message);
    }
    std::vector<std::string> Lines() {
        std::lock_guard<std::mutex> lock(mutex_);
        return lines_;
    }

private:
    std::mutex mutex_;
    std::vector<std::string> lines_;
};

constexpr std::array<std::pair<std::string_view, crow::HTTPMethod>, 7> kMethods = {{
    { "GET", crow::HTTPMethod::Get },
    { "POST", crow::HTTPMethod::Post },
    { "PUT", crow::HTTPMethod::Put },
    { "DELETE", crow::HTTPMethod::Delete },
    { "PATCH", crow::HTTPMethod::Patch },
    { "HEAD", crow::HTTPMethod::Head },
    { "OPTIONS", crow::HTTPMethod::Options },
}};

std::optional<crow::HTTPMethod> MethodFromName(std::string_view name) {
    for (const auto& [methodName, method] : kMethods) {
        if (methodName == name) {
            return method;
        }
    }
    return std::nullopt;
}

// Crow's node marker: 3 spaces per level, then "└➝ ", then the key.
constexpr std::string_view kNodeMarker = "\xE2\x94\x94\xE2\x9E\x9D ";
// The root line: "└➙ ROOT".
constexpr std::string_view kRootMarker = "\xE2\x94\x94\xE2\x9E\x99 ROOT";

}  // namespace

std::string MethodName(crow::HTTPMethod method) {
    for (const auto& [methodName, value] : kMethods) {
        if (value == method) {
            return std::string(methodName);
        }
    }
    return crow::method_name(method);
}

std::vector<Candidate> ParseRoutingTree(const std::vector<std::string>& lines) {
    std::vector<Candidate> candidates;
    std::optional<crow::HTTPMethod> method;
    // keys[level - 1] is the key of the current node at that level.
    std::vector<std::string> keys;
    for (const std::string& line : lines) {
        if (line.find(kRootMarker) != std::string::npos) {
            keys.clear();
            continue;
        }
        const size_t marker = line.find(kNodeMarker);
        if (marker == std::string::npos) {
            // A method line ("GET"), or anything else Crow logged at Debug.
            method = MethodFromName(line);
            keys.clear();
            continue;
        }
        if (!method.has_value()) {
            continue;
        }
        const size_t level = marker / 3;
        if (level == 0) {
            continue;
        }
        keys.resize(level - 1);
        keys.push_back(line.substr(marker + kNodeMarker.size()));
        std::string rule;
        for (const std::string& key : keys) {
            rule += key;
        }
        candidates.push_back(Candidate{ *method, rule });
    }
    return candidates;
}

std::vector<Candidate> ListCandidates(WebApp& webApp) {
    CaptureHandler capture;
    const crow::LogLevel level = crow::logger::get_current_log_level();
    crow::logger::setHandler(&capture);
    crow::logger::setLogLevel(crow::LogLevel::Debug);
    webApp.GetApp().debug_print();
    crow::logger::setLogLevel(level);
    // Puts back the handler that routes Crow's lines into our log.
    InitializeLogging();
    return ParseRoutingTree(capture.Lines());
}

std::string ConcreteUrl(const std::string& rule) {
    static const std::array<std::pair<std::string_view, std::string_view>, 5> kTags = {{
        { "<int>", "1" },
        { "<uint>", "1" },
        { "<double>", "1" },
        { "<string>", "census" },
        { "<path>", "census" },
    }};
    std::string url = rule;
    for (const auto& [tag, value] : kTags) {
        size_t position = 0;
        while ((position = url.find(tag, position)) != std::string::npos) {
            url.replace(position, tag.size(), value);
            position += value.size();
        }
    }
    return url;
}

Probe ProbeRoute(WebApp& webApp, const Candidate& candidate) {
    crow::request req;
    req.method = candidate.method;
    req.url = ConcreteUrl(candidate.rule);
    if (candidate.method == crow::HTTPMethod::Post
        || candidate.method == crow::HTTPMethod::Put
        || candidate.method == crow::HTTPMethod::Patch) {
        req.body = "{}";
        req.add_header("Content-Type", "application/json");
    }
    crow::response resp;
    webApp.GetApp().handle_full(req, resp);
    // An endpoint that queued work re-enters the test's connection.
    ThreadPool::GetInstance().Shutdown();
    return Probe{ resp.code, resp.body };
}

bool IsRoute(const Probe& probe) {
    return !((probe.code == 404 || probe.code == 405) && probe.body.empty());
}

std::vector<PublicRoute>& PublicRoutes() {
    static std::vector<PublicRoute> routes;
    return routes;
}

PublicRouteRegistrar::PublicRouteRegistrar(std::vector<PublicRoute> routes) {
    for (PublicRoute& route : routes) {
        PublicRoutes().push_back(std::move(route));
    }
}

const PublicRoute* FindPublicRoute(const Candidate& candidate) {
    const std::string method = MethodName(candidate.method);
    for (const PublicRoute& route : PublicRoutes()) {
        if (route.method == method && route.rule == candidate.rule) {
            return &route;
        }
    }
    return nullptr;
}

// ---- The permission matrix (6b.1) -----------------------------------------

namespace {

constexpr std::string_view kSessionCookie = "session_token";
constexpr std::string_view kStaffTestRole = "census_staff";

std::string RouteName(const Candidate& candidate) {
    return MethodName(candidate.method) + " " + candidate.rule;
}

bool CarriesBody(crow::HTTPMethod method) {
    return method == crow::HTTPMethod::Post
        || method == crow::HTTPMethod::Put
        || method == crow::HTTPMethod::Patch;
}

Probe Send(WebApp& webApp, crow::HTTPMethod method, const std::string& url, const std::string& body) {
    crow::request req;
    req.method = method;
    // A probe address may carry a query (a row's probeUrl: a date range the
    // route checks before its gate). Crow's server splits it off itself;
    // handle_full doesn't.
    const size_t query = url.find('?');
    req.url = url.substr(0, query);
    if (query != std::string::npos) {
        req.url_params = crow::query_string(url);
    }
    if (CarriesBody(method)) {
        req.body = body;
        req.add_header("Content-Type", "application/json");
    }
    crow::response resp;
    webApp.GetApp().handle_full(req, resp);
    // An endpoint that queued work re-enters the test's connection; flush it
    // before the savepoint is rolled back.
    ThreadPool::GetInstance().Shutdown();
    return Probe{ resp.code, resp.body };
}

// Runs `work` in a savepoint and rolls it back, whatever happened: the
// route's writes, the caller's session, an aborted statement.
template <typename Work>
auto InSavepoint(Transaction& transaction, std::string_view name, Work work) {
    const std::string savepoint(name);
    transaction.RunSqlStatement("SAVEPOINT " + savepoint);
    try {
        auto result = work();
        transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT " + savepoint);
        return result;
    } catch (...) {
        transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT " + savepoint);
        throw;
    }
}

void SignOut(EndpointTestHelper& endpointHelper) {
    endpointHelper.GetCookieManagerTest()->ClearCookies();
}

// A fresh session per request: a route may end the one it was sent with
// (logout), and the savepoint takes each session away again anyway.
void SignIn(Transaction& transaction, EndpointTestHelper& endpointHelper, const std::string& email) {
    SignOut(endpointHelper);
    Auth::PersonHelper personHelper(endpointHelper.GetWebApp().GetDatabaseHelper());
    std::string token;
    if (!personHelper.CreateSessionToken(
            transaction, endpointHelper.GetSecretsHelper(), email, token)) {
        throw std::runtime_error("RouteCensus: no session for " + email);
    }
    Auth::CookieProperties properties;
    properties.path = "/";
    properties.sameSite = Auth::CookieSameSitePolicy::None;
    endpointHelper.GetCookieManagerTest()->SetCookie(kSessionCookie, token, properties);
}

// Sends one request as the caller whose email is given (empty: signed out).
Probe SendAs(
    Transaction& transaction,
    EndpointTestHelper& endpointHelper,
    const std::string& email,
    crow::HTTPMethod method,
    const std::string& url,
    const std::string& body) {
    return InSavepoint(transaction, "route_census_request", [&]() {
        if (email.empty()) {
            SignOut(endpointHelper);
        } else {
            SignIn(transaction, endpointHelper, email);
        }
        Probe probe = Send(endpointHelper.GetWebApp(), method, url, body);
        SignOut(endpointHelper);
        return probe;
    });
}

Answer ObservedAnswer(int code) {
    if (code == 401) return Answer::SignIn;
    if (code == 403) return Answer::Forbidden;
    return Answer::Allowed;
}

std::string AccessSource(const Access& access) {
    auto same = [&](const Access& other) {
        return access.signedOut == other.signedOut && access.member == other.member
            && access.staff == other.staff && access.admin == other.admin;
    };
    if (same(kPublicAccess)) return "kPublicAccess";
    if (same(kSignedInAccess)) return "kSignedInAccess";
    if (same(kStaffAccess)) return "kStaffAccess";
    if (same(kAdminAccess)) return "kAdminAccess";
    auto name = [](Answer answer) { return "Answer::" + AnswerName(answer); };
    return "Access{ " + name(access.signedOut) + ", " + name(access.member) + ", "
        + name(access.staff) + ", " + name(access.admin) + " }";
}

std::string BodyStart(const std::string& body) {
    return body.substr(0, 120);
}

void CreatePerson(Transaction& transaction, DatabaseHelper databaseHelper, const std::string& email, const std::string& firstName) {
    Auth::PersonHelper personHelper(databaseHelper);
    personHelper.CreateFullyValidatedUser(
        transaction, Auth::PersonInfo{ email, firstName, "Census" }, "Census-Password-1!");
}

int64_t PersonId(Transaction& transaction, DatabaseHelper databaseHelper, const std::string& email) {
    TableHelpers::People people(databaseHelper);
    KeyValueTable person = people.LookupPersonByEmail(transaction, email);
    return std::stoll(person.at(std::string(DbSchema::kPeopleId)));
}

void AssignRoles(
    Transaction& transaction, DatabaseHelper databaseHelper,
    int64_t personId, const std::vector<std::string>& roleNames) {
    TableHelpers::Roles roles(databaseHelper);
    TableHelpers::RoleAssignments roleAssignments(databaseHelper);
    for (const std::string& roleName : roleNames) {
        KeyValueTable role = roles.GetRole(transaction, roleName);
        roleAssignments.AddRoleAssignment(
            transaction, personId, std::stoll(role.at(std::string(DbSchema::kRolesId))));
    }
}

CallerRoles FrameworkCallerRoles() {
    CallerRoles roles;
    roles.seed = [](Transaction& transaction, DatabaseHelper databaseHelper,
                    DbSchema::DatabaseInfo databaseInfo) {
        PopulateFrameworkTables(transaction, databaseHelper, databaseInfo);
        // The framework has no staff role, only the staff_access permission
        // its staff endpoints check, so its staff caller holds a role with it.
        TableHelpers::Roles rolesTable(databaseHelper);
        TableHelpers::Permissions permissions(databaseHelper);
        TableHelpers::RolePermissions rolePermissions(databaseHelper);
        const int64_t roleId = rolesTable.AddRole(
            transaction, kStaffTestRole, "The route census's staff caller.");
        KeyValueTable staffAccess =
            permissions.GetPermission(transaction, DbSchema::kPermissionStaffAccess);
        rolePermissions.AddRolePermission(
            transaction, roleId, std::stoll(staffAccess.at(std::string(DbSchema::kPermissionsId))));
    };
    roles.staffRoles = { std::string(kStaffTestRole) };
    roles.adminRoles = { std::string(DbSchema::kRoleNameAdmin) };
    return roles;
}

}  // namespace

std::string AnswerName(Answer answer) {
    switch (answer) {
        case Answer::Allowed: return "Allowed";
        case Answer::SignIn: return "SignIn";
        case Answer::Forbidden: return "Forbidden";
        case Answer::NotFound: return "NotFound";
        case Answer::NotApplicable: return "NotApplicable";
    }
    return "?";
}

bool AnswerMatches(Answer expected, int code) {
    switch (expected) {
        case Answer::Allowed: return code != 401 && code != 403;
        case Answer::SignIn: return code == 401;
        case Answer::Forbidden: return code == 403;
        case Answer::NotFound: return code == 404;
        case Answer::NotApplicable: return true;
    }
    return false;
}

MatrixRow Row(std::string method, std::string rule, Access access, std::string note) {
    MatrixRow row;
    row.method = std::move(method);
    row.rule = std::move(rule);
    row.access = access;
    row.note = std::move(note);
    return row;
}

MatrixRow ProbedRow(
    std::string method, std::string rule, Access access,
    std::string probeUrl, std::string probeBody, std::string note) {
    MatrixRow row = Row(std::move(method), std::move(rule), access, std::move(note));
    row.probeUrl = std::move(probeUrl);
    row.probeBody = std::move(probeBody);
    return row;
}

MatrixRow OwnedRow(
    std::string method, std::string rule, Access access,
    Answer otherMembersIds, OwnedRowFactory ownedRow, std::string note) {
    MatrixRow row = Row(std::move(method), std::move(rule), access, std::move(note));
    row.otherMembersIds = otherMembersIds;
    row.ownedRow = std::move(ownedRow);
    return row;
}

MatrixRow KnownBug(MatrixRow row, std::string whatIsWrong) {
    row.knownBug = std::move(whatIsWrong);
    return row;
}

std::vector<MatrixRow>& MatrixRows() {
    static std::vector<MatrixRow> rows;
    return rows;
}

MatrixRowRegistrar::MatrixRowRegistrar(std::vector<MatrixRow> rows) {
    for (MatrixRow& row : rows) {
        MatrixRows().push_back(std::move(row));
    }
}

const MatrixRow* FindMatrixRow(const std::vector<MatrixRow>& rows, const Candidate& candidate) {
    const std::string method = MethodName(candidate.method);
    for (const MatrixRow& row : rows) {
        if (row.method == method && row.rule == candidate.rule) {
            return &row;
        }
    }
    return nullptr;
}

CallerRoles& RegisteredCallerRoles() {
    static CallerRoles roles = FrameworkCallerRoles();
    return roles;
}

CallerRolesRegistrar::CallerRolesRegistrar(CallerRoles roles) {
    RegisteredCallerRoles() = std::move(roles);
}

Callers MakeCallers(
    Transaction& transaction, EndpointTestHelper& endpointHelper, const CallerRoles& roles) {
    WebApp& webApp = endpointHelper.GetWebApp();
    DatabaseHelper databaseHelper = webApp.GetDatabaseHelper();
    roles.seed(transaction, databaseHelper, webApp.GetDatabaseInfo());
    // Each request signs in afresh, so a session lasts the census's length.
    endpointHelper.GetSecretsHelper()->AddSecret(
        transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(60LL * 60LL * 1000000LL));

    Callers callers;
    callers.memberEmail = "census-member@example.com";
    callers.staffEmail = "census-staff@example.com";
    callers.adminEmail = "census-admin@example.com";
    callers.ownerEmail = "census-owner@example.com";
    CreatePerson(transaction, databaseHelper, callers.memberEmail, "Member");
    CreatePerson(transaction, databaseHelper, callers.staffEmail, "Staff");
    CreatePerson(transaction, databaseHelper, callers.adminEmail, "Admin");
    CreatePerson(transaction, databaseHelper, callers.ownerEmail, "Owner");
    callers.memberId = PersonId(transaction, databaseHelper, callers.memberEmail);
    callers.staffId = PersonId(transaction, databaseHelper, callers.staffEmail);
    callers.adminId = PersonId(transaction, databaseHelper, callers.adminEmail);
    callers.ownerId = PersonId(transaction, databaseHelper, callers.ownerEmail);
    AssignRoles(transaction, databaseHelper, callers.staffId, roles.staffRoles);
    AssignRoles(transaction, databaseHelper, callers.adminId, roles.adminRoles);
    return callers;
}

std::vector<std::string> RunMatrix(
    Transaction& transaction,
    EndpointTestHelper& endpointHelper,
    const Callers& callers,
    const std::vector<Candidate>& routes,
    const std::vector<MatrixRow>& rows) {
    std::vector<std::string> problems;
    std::set<std::string> seen;

    struct Cell {
        const char* caller;
        const std::string* email;
        Answer Access::*answer;
    };
    const std::string signedOut;
    const std::array<Cell, 4> cells = {{
        { "signed out", &signedOut, &Access::signedOut },
        { "member", &callers.memberEmail, &Access::member },
        { "staff", &callers.staffEmail, &Access::staff },
        { "admin", &callers.adminEmail, &Access::admin },
    }};

    for (const Candidate& route : routes) {
        const std::string name = RouteName(route);
        seen.insert(name);
        const MatrixRow* row = FindMatrixRow(rows, route);
        const std::string url = row != nullptr && !row->probeUrl.empty()
            ? row->probeUrl : ConcreteUrl(route.rule);
        const std::string body = row != nullptr && !row->probeBody.empty()
            ? row->probeBody : std::string("{}");

        Access observed;
        std::vector<std::string> wrong;
        for (const Cell& cell : cells) {
            const Probe probe = SendAs(
                transaction, endpointHelper, *cell.email, route.method, url, body);
            observed.*cell.answer = ObservedAnswer(probe.code);
            if (row != nullptr && !AnswerMatches(row->access.*cell.answer, probe.code)) {
                wrong.push_back(name + " as " + cell.caller + ": expected "
                    + AnswerName(row->access.*cell.answer) + ", got "
                    + std::to_string(probe.code) + ": " + BodyStart(probe.body));
            }
        }
        if (row == nullptr) {
            problems.push_back("no matrix row: " + name + ". What it answers now, to "
                "check and add: { \"" + MethodName(route.method) + "\", \"" + route.rule
                + "\", " + AccessSource(observed) + " },");
            continue;
        }

        if (row->otherMembersIds != Answer::NotApplicable && !row->ownedRow) {
            problems.push_back(name + ": the row expects " + AnswerName(row->otherMembersIds)
                + " for another member's ids but has no ownedRow to make one");
        } else if (row->otherMembersIds != Answer::NotApplicable) {
            InSavepoint(transaction, "route_census_owned_row", [&]() {
                OwnedRowContext context{ transaction, endpointHelper, callers.ownerId, callers.memberId };
                const OwnedRequest request = row->ownedRow(context);
                // The member first: a route that wrongly lets them through may
                // change or delete the row, and the owner's check comes after.
                const Probe member = SendAs(
                    transaction, endpointHelper, callers.memberEmail, route.method, request.url, request.body);
                if (!AnswerMatches(row->otherMembersIds, member.code)) {
                    wrong.push_back(name + " as a member using another member's ids ("
                        + request.url + "): expected " + AnswerName(row->otherMembersIds)
                        + ", got " + std::to_string(member.code) + ": " + BodyStart(member.body));
                }
                const Probe owner = SendAs(
                    transaction, endpointHelper, callers.ownerEmail, route.method, request.url, request.body);
                if (owner.code == 401 || owner.code == 403 || owner.code == 404) {
                    // Never a known bug: the probe itself is broken.
                    problems.push_back(name + " as the row's owner (" + request.url
                        + "): got " + std::to_string(owner.code)
                        + ", so the member's answer proves nothing; fix the ownedRow: "
                        + BodyStart(owner.body));
                }
                return 0;
            });
        }

        if (row->knownBug.empty()) {
            problems.insert(problems.end(), wrong.begin(), wrong.end());
        } else if (wrong.empty()) {
            problems.push_back(name + " answers every caller as its row says now, but the "
                "row is marked as a known bug (" + row->knownBug + "); take the mark off");
        }
    }

    for (const MatrixRow& row : rows) {
        const std::string name = row.method + " " + row.rule;
        if (!seen.count(name)) {
            problems.push_back("matrix row isn't a route: " + name);
        }
    }
    return problems;
}

}  // namespace RouteCensus
