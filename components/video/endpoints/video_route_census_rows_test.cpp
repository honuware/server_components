#include <set>
#include <string>

#include <gtest/gtest.h>

#include "business_logic/auth/server_config.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/route_census.h"
#include "test/src/util/database_test_helper.h"

// The video routes' entries in the route census's public list and permission
// matrix (testing/endpoints/route_census.h). They register from here, so they
// are in the census of exactly the test programs that link the video tests.

namespace {

using RouteCensus::Answer;
using RouteCensus::kAdminAccess;
using RouteCensus::kPublicAccess;
using RouteCensus::OwnedRow;
using RouteCensus::Row;

const RouteCensus::PublicRouteRegistrar g_videoPublicRoutes({
    { "GET", "/api/videos", "The site's videos: a signed-out visitor gets the public ones." },
    { "GET", "/api/video/<int>", "One video: 404 unless it is public or the caller may watch it." },
    { "POST", "/api/video_by_share", "A video by its share link: the token is the credential." },
});

// A private video of the owner's. Written without the video tests' helpers,
// which need a TestDatabaseUtil the census doesn't hand out.
RouteCensus::OwnedRequest PrivateVideo(RouteCensus::OwnedRowContext& context) {
    const std::string id = context.transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO videos (title, owner_person_id, status, visibility) "
        "VALUES ('Census video', $1::bigint, 'ready', 'private') RETURNING id",
        std::to_string(context.ownerPersonId));
    return { "/api/video/" + id };
}

const char* const kManagers =
    "An admin or a holder of manage_videos, which no role has until the app gives it one.";

const RouteCensus::MatrixRowRegistrar g_videoMatrixRows({
    Row("GET", "/api/videos", kPublicAccess, "Each caller gets the videos they may watch."),
    OwnedRow("GET", "/api/video/<int>", kPublicAccess, Answer::NotFound, &PrivateVideo),
    Row("POST", "/api/video_by_share", kPublicAccess, "Reads no session."),
    Row("GET", "/api/manage_videos", kAdminAccess, kManagers),
    Row("POST", "/api/video_create", kAdminAccess, kManagers),
    Row("POST", "/api/video_update", kAdminAccess, kManagers),
    Row("POST", "/api/video_delete", kAdminAccess, kManagers),
    Row("POST", "/api/video_share_link_create", kAdminAccess, kManagers),
    Row("POST", "/api/video_share_link_revoke", kAdminAccess, kManagers),
    Row("GET", "/api/video_share_links/<int>", kAdminAccess, kManagers),
    Row("GET", "/api/video_templates", kAdminAccess, kManagers),
    Row("POST", "/api/video_template_save", kAdminAccess, kManagers),
    Row("POST", "/api/video_template_delete", kAdminAccess, kManagers),
    Row("POST", "/api/video_chapters_save", kAdminAccess, kManagers),
    Row("GET", "/api/video_chapter_kinds", kAdminAccess, kManagers),
    Row("POST", "/api/video_chapter_kind_save", kAdminAccess, kManagers),
    Row("POST", "/api/video_chapter_kind_delete", kAdminAccess, kManagers),
});

}  // namespace

// The census fails for a route with no row. This is the other way round: every row
// here is a route the app really serves, so none outlives its route.
TEST(VideoRouteCensusRowsTest, EveryRowIsARegisteredRoute) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoCensusRows", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        std::set<std::string> served;
        for (const RouteCensus::Candidate& candidate :
             RouteCensus::ListCandidates(endpointHelper.GetWebApp())) {
            served.insert(RouteCensus::MethodName(candidate.method) + " " + candidate.rule);
        }
        int rows = 0;
        for (const RouteCensus::MatrixRow& row : RouteCensus::MatrixRows()) {
            if (row.rule.rfind("/api/video", 0) == 0 || row.rule == "/api/manage_videos") {
                ++rows;
                EXPECT_EQ(served.count(row.method + " " + row.rule), 1u) << row.method << " " << row.rule;
            }
        }
        EXPECT_EQ(rows, 17);
    });
    Auth::ServerConfig::Shutdown();
}
