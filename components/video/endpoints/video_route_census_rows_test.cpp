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
using RouteCensus::kSignedInAccess;
using RouteCensus::OwnedRow;
using RouteCensus::Row;

const RouteCensus::PublicRouteRegistrar g_videoPublicRoutes({
    { "GET", "/api/videos", "The site's videos: a signed-out visitor gets the public ones." },
    { "GET", "/api/video/<int>", "One video: 404 unless it is public or the caller may watch it." },
    { "POST", "/api/video_by_share", "A video by its share link: the token is the credential." },
    { "GET", "/api/video_library_groups", "The videos page's filters: counts of what a visitor may watch." },
    { "GET", "/api/video_library_videos", "A page of the filtered library: the public ones, signed out." },
    { "GET", "/api/video_library_suggestions", "Choices for a filter, from what a visitor may watch." },
    { "GET", "/api/video_library_continue", "What the caller started: nothing for a visitor." },
    { "GET", "/api/video_library_next", "The next video under a tag: 404 unless the caller may watch." },
    { "GET", "/api/video_transcript", "What a video says: 404 unless the caller may watch it." },
    { "GET", "/api/video_transcript_search", "Finds what is said, in the videos a visitor may watch." },
});

// A private video of the owner's. Written without the video tests' helpers,
// which need a TestDatabaseUtil the census doesn't hand out.
std::string AddPrivateVideo(RouteCensus::OwnedRowContext& context) {
    return context.transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO videos (title, owner_person_id, status, visibility) "
        "VALUES ('Census video', $1::bigint, 'ready', 'private') RETURNING id",
        std::to_string(context.ownerPersonId));
}

RouteCensus::OwnedRequest PrivateVideo(RouteCensus::OwnedRowContext& context) {
    return { "/api/video/" + AddPrivateVideo(context) };
}

RouteCensus::OwnedRequest PrivateVideosTranscript(RouteCensus::OwnedRowContext& context) {
    return { "/api/video_transcript?video_id=" + AddPrivateVideo(context) };
}

const char* const kManagers =
    "An admin or a holder of manage_videos, which no role has until the app gives it one.";

const char* const kWhatTheyMayWatch =
    "Each caller gets counts and videos of what they may watch, by the rule /api/videos lists by.";
const char* const kTheirOwn =
    "The session's own watching and saving: no route takes a person's ID.";
const char* const kManagersAndInstructors =
    "As the managing routes, and an instructor of a video: a member is neither.";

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
    Row("GET", "/api/video_library_groups", kPublicAccess, kWhatTheyMayWatch),
    Row("GET", "/api/video_library_videos", kPublicAccess, kWhatTheyMayWatch),
    Row("GET", "/api/video_library_suggestions", kPublicAccess, kWhatTheyMayWatch),
    Row("GET", "/api/video_library_continue", kPublicAccess, "The caller's own; empty signed out."),
    Row("GET", "/api/video_library_next", kPublicAccess, kWhatTheyMayWatch),
    Row("POST", "/api/video_progress", kSignedInAccess, kTheirOwn),
    Row("POST", "/api/video_save", kSignedInAccess, kTheirOwn),
    Row("POST", "/api/video_unsave", kSignedInAccess, kTheirOwn),
    Row("GET", "/api/video_saved", kSignedInAccess, kTheirOwn),
    Row("GET", "/api/video_saved_views", kSignedInAccess, kTheirOwn),
    Row("POST", "/api/video_saved_view_save", kSignedInAccess, kTheirOwn),
    Row("POST", "/api/video_saved_view_delete", kSignedInAccess, kTheirOwn),
    Row("GET", "/api/video_categories", kAdminAccess, kManagersAndInstructors),
    Row("POST", "/api/video_category_save", kAdminAccess, kManagers),
    Row("POST", "/api/video_categories_reorder", kAdminAccess, kManagers),
    Row("POST", "/api/video_category_delete", kAdminAccess, kManagers),
    Row("GET", "/api/video_tags", kAdminAccess, kManagersAndInstructors),
    Row("POST", "/api/video_tag_rename", kAdminAccess, kManagers),
    Row("POST", "/api/video_tag_merge", kAdminAccess, kManagers),
    Row("POST", "/api/video_tag_delete", kAdminAccess, kManagers),
    Row("GET", "/api/video_instructor_choices", kAdminAccess, kManagers),
    Row("GET", "/api/video_tag_videos/<int>", kAdminAccess, kManagersAndInstructors),
    Row("POST", "/api/video_tag_order_save", kAdminAccess, kManagersAndInstructors),
    Row("POST", "/api/video_transcript_save", kAdminAccess, kManagersAndInstructors),
    OwnedRow("GET", "/api/video_transcript", kPublicAccess, Answer::NotFound,
        &PrivateVideosTranscript),
    Row("GET", "/api/video_transcript_search", kPublicAccess, kWhatTheyMayWatch),
    Row("GET", "/api/video_search_totals", kAdminAccess, kManagers),
    Row("POST", "/api/video_poster/<int>/<string>", kAdminAccess, kManagersAndInstructors),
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
        EXPECT_EQ(rows, 45);
    });
    Auth::ServerConfig::Shutdown();
}
