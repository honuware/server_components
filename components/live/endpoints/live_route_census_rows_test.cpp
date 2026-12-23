#include <set>
#include <string>

#include <gtest/gtest.h>

#include "endpoints/live_endpoint_test_support.h"
#include "endpoints/route_census.h"
#include "test/src/util/database_test_helper.h"

// The live routes' entries in the route census's public list and permission matrix
// (testing/endpoints/route_census.h), registered from here so that they are in the
// census of exactly the test programs that link the live tests.

namespace {

using RouteCensus::Answer;
using RouteCensus::kAdminAccess;
using RouteCensus::kPublicAccess;
using RouteCensus::kSignedInAccess;
using RouteCensus::OwnedRow;
using RouteCensus::Row;

const RouteCensus::PublicRouteRegistrar g_livePublicRoutes({
    { "GET", "/api/live_sessions", "The site's sessions: a signed-out visitor gets the public ones." },
    { "GET", "/api/live_session/<int>", "One session: 404 unless the caller may watch it." },
    { "POST", "/api/live_signal", "The mailbox: 404 for everybody it isn't for, signed out or not." },
    { "GET", "/api/live_signals", "The mailbox: 404 for everybody it isn't for, signed out or not." },
    { "GET", "/api/live_connection_settings", "404 for everybody the mailbox isn't for, signed out or not." },
    { "POST", "/api/live_view_signal", "A guest's view: the key in the header is the credential." },
    { "GET", "/api/live_view_signals", "A guest's view: the key in the header is the credential." },
    { "GET", "/api/live_view_connection_settings", "A guest's view: the key in the header is the credential." },
});

// A session belongs to nobody, so the "owner" is somebody who holds its permission and
// the other member doesn't.
RouteCensus::OwnedRequest SessionForHolders(RouteCensus::OwnedRowContext& context) {
    context.endpointHelper.GrantPermissionToPerson(
        context.transaction, context.ownerPersonId, "live_census");
    const std::string id = context.transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO live_sessions (title, scheduled_start_at, visibility) "
        "VALUES ('Census session', 1, 'permission') RETURNING id");
    context.transaction.RunSqlStatement(
        "INSERT INTO live_session_permissions (live_session_id, permission_id) "
        "SELECT $1::bigint, id FROM permissions WHERE name = 'live_census'", id);
    return { "/api/live_session/" + id };
}

const char* const kManagers =
    "An admin or a holder of manage_videos, which no role has until the app gives it one.";
const char* const kOwn = "Acts on the caller's own request, found by who they are.";
const char* const kMailbox = "404 signed out; past that, the guest's or host's own place decides.";
const char* const kViewKey = "Reads no session: the guest-view key decides.";
constexpr RouteCensus::Access kMailboxAccess = {
    Answer::NotFound, Answer::Allowed, Answer::Allowed, Answer::Allowed };
constexpr RouteCensus::Access kViewAccess = {
    Answer::NotFound, Answer::NotFound, Answer::NotFound, Answer::NotFound };

const RouteCensus::MatrixRowRegistrar g_liveMatrixRows({
    Row("GET", "/api/live_sessions", kPublicAccess, "Each caller gets the sessions they may watch."),
    OwnedRow("GET", "/api/live_session/<int>", kPublicAccess, Answer::NotFound, &SessionForHolders),
    Row("GET", "/api/manage_live_sessions", kAdminAccess, kManagers),
    Row("POST", "/api/live_session_create", kAdminAccess, kManagers),
    Row("POST", "/api/live_session_update", kAdminAccess, kManagers),
    Row("POST", "/api/live_session_start", kAdminAccess, kManagers),
    Row("POST", "/api/live_session_end", kAdminAccess, kManagers),
    Row("POST", "/api/live_session_cancel", kAdminAccess, kManagers),
    Row("POST", "/api/live_session_attach_recording", kAdminAccess, kManagers),
    Row("GET", "/api/live_participation/<int>", kSignedInAccess, kOwn),
    Row("POST", "/api/live_join_request", kSignedInAccess, kOwn),
    Row("POST", "/api/live_join_cancel", kSignedInAccess, kOwn),
    Row("POST", "/api/live_stage_enter", kSignedInAccess, kOwn),
    Row("POST", "/api/live_stage_leave", kSignedInAccess, kOwn),
    Row("GET", "/api/live_participants/<int>", kAdminAccess, kManagers),
    Row("POST", "/api/live_participant_invite", kAdminAccess, kManagers),
    Row("POST", "/api/live_participant_decline", kAdminAccess, kManagers),
    Row("POST", "/api/live_participant_send_back", kAdminAccess, kManagers),
    Row("POST", "/api/live_participant_remove", kAdminAccess, kManagers),
    Row("POST", "/api/live_signal", kMailboxAccess, kMailbox),
    Row("GET", "/api/live_signals", kMailboxAccess, kMailbox),
    Row("GET", "/api/live_connection_settings", kMailboxAccess, kMailbox),
    Row("POST", "/api/live_guest_view_key_create", kAdminAccess, kManagers),
    Row("POST", "/api/live_view_signal", kViewAccess, kViewKey),
    Row("GET", "/api/live_view_signals", kViewAccess, kViewKey),
    Row("GET", "/api/live_view_connection_settings", kViewAccess, kViewKey),
    Row("POST", "/api/admin/cleanup_live_signals", kAdminAccess),
});

}  // namespace

// The census fails for a route with no row. This is the other way round: every row
// here is a route the app really serves.
TEST(LiveRouteCensusRowsTest, EveryRowIsARegisteredRoute) {
    LiveTest::ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveCensusRows", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        std::set<std::string> served;
        for (const RouteCensus::Candidate& candidate :
             RouteCensus::ListCandidates(endpointHelper.GetWebApp())) {
            served.insert(RouteCensus::MethodName(candidate.method) + " " + candidate.rule);
        }
        int rows = 0;
        for (const RouteCensus::MatrixRow& row : RouteCensus::MatrixRows()) {
            if (row.rule.rfind("/api/live_", 0) == 0 || row.rule == "/api/manage_live_sessions"
                || row.rule == "/api/admin/cleanup_live_signals") {
                ++rows;
                EXPECT_EQ(served.count(row.method + " " + row.rule), 1u) << row.method << " " << row.rule;
            }
        }
        EXPECT_EQ(rows, 27);
    });
}
