#include "endpoints/video_saved.h"

#include <memory>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/watch_routes_gate.h"
#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using namespace VideoTest;

std::string S(int64_t id) { return std::to_string(id); }

std::string VideoBody(int64_t videoId, const std::string& more = "") {
    return R"({"video_id":)" + S(videoId) + (more.empty() ? "" : "," + more) + "}";
}

std::vector<std::string> Titles(const crow::response& response) {
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> titles;
    if (response.code == 200) {
        const Json::Value parsed = Parse(response);
        for (const Json::Value& item : parsed["items"].GetArray()) {
            titles.push_back(item["title"].Get<std::string>());
        }
    }
    return titles;
}

std::vector<std::string> ViewNames(EndpointTestHelper& endpointHelper) {
    const crow::response response = Get(endpointHelper, "/api/video_saved_views");
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> names;
    if (response.code == 200) {
        const Json::Value parsed = Parse(response);
        for (const Json::Value& item : parsed["items"].GetArray()) {
            names.push_back(item["name"].Get<std::string>() + "=" + item["stack"].Get<std::string>()
                + "/" + item["search"].Get<std::string>());
        }
    }
    return names;
}

TEST(VideoSavedEndpointTest, ProgressIsKeptAndFinishedAtNinetyPercent) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SavedProgress", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "progress-owner@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, owner, "Ten minutes");
        const int64_t closed = AddPlayableVideo(transaction, testDb, owner, "Closed", "private");
        transaction.RunSqlStatement("UPDATE videos SET duration_ms = 600000");
        const auto progress = [&](const std::string& more) {
            return Post(endpointHelper, "/api/video_progress", VideoBody(video, more));
        };

        // A visitor's watching isn't kept.
        EXPECT_EQ(progress(R"("position_ms":1000)").code, 401);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_watches"), "0");

        endpointHelper.SignInAsNewPerson(transaction, "progress-member@example.com");
        crow::response response = progress(R"("position_ms":300000)");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_FALSE(Parse(response)["finished"].Get<bool>());
        EXPECT_EQ(Parse(response)["position_ms"].Get<int64_t>(), 300000);
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")),
            ElementsAre("Ten minutes"));
        // Ninety percent of its own length, whatever the player says the length is.
        EXPECT_FALSE(Parse(progress(R"("position_ms":539000,"duration_ms":1000)"))["finished"].Get<bool>());
        EXPECT_TRUE(Parse(progress(R"("position_ms":540000)"))["finished"].Get<bool>());
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")), IsEmpty());
        // Watching again moves the position and leaves it finished.
        response = progress(R"("position_ms":5000)");
        EXPECT_TRUE(Parse(response)["finished"].Get<bool>());
        EXPECT_EQ(Parse(response)["position_ms"].Get<int64_t>(), 5000);

        // Mark as watched, and its undo, which leave the position.
        EXPECT_FALSE(Parse(progress(R"("watched":false)"))["finished"].Get<bool>());
        response = progress(R"("watched":true)");
        EXPECT_TRUE(Parse(response)["finished"].Get<bool>());
        EXPECT_EQ(Parse(response)["position_ms"].Get<int64_t>(), 5000);
        EXPECT_FALSE(Parse(progress(R"("watched":false,"position_ms":7000)"))["finished"].Get<bool>());
        EXPECT_TRUE(Parse(Get(endpointHelper, "/api/video/" + S(video)))["position_ms"].Get<int64_t>() == 7000);

        // A video they may not watch, and requests that say too little.
        EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
            VideoBody(closed, R"("position_ms":1)")).code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
            VideoBody(999999, R"("watched":true)")).code, 404);
        EXPECT_EQ(progress("").code, 400);
        EXPECT_EQ(progress(R"("position_ms":-1)").code, 400);
        {
            const crow::response refused = progress(R"("position_ms":10,"duration_ms":-1)");
            EXPECT_EQ(refused.code, 400);
            EXPECT_THAT(refused.body, HasSubstr("duration_ms"));
            EXPECT_EQ(progress(R"("position_ms":10,"duration_ms":"long")").code, 400);
        }
        EXPECT_EQ(progress(R"("position_ms":"half")").code, 400);
        EXPECT_EQ(progress(R"("watched":"yes")").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_progress", R"({"position_ms":1})").code, 400);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_watches"), "1");
    });
}

TEST(VideoSavedEndpointTest, SavingUnsavingAndWhatShowsWhenAccessChanges) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SavedList", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "saved-owner@example.com");
        const int64_t open = AddPlayableVideo(transaction, testDb, owner, "Open");
        const int64_t members = AddPlayableVideo(transaction, testDb, owner, "Members");
        const int64_t gold = AddPermission(transaction, testDb, "saved_gold");
        LimitToPermission(transaction, testDb, members, gold);

        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(open)).code, 401);
        EXPECT_EQ(Post(endpointHelper, "/api/video_unsave", VideoBody(open)).code, 401);
        EXPECT_EQ(Get(endpointHelper, "/api/video_saved").code, 401);

        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "saved-member@example.com");
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(members)).code, 404);
        endpointHelper.GrantPermissionToPerson(transaction, member, "saved_gold");
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(open)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(members)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(members)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
            VideoBody(members, R"("position_ms":1000)")).code, 200);
        transaction.RunSqlStatement("UPDATE video_saves SET created_at = id");
        crow::response response = Get(endpointHelper, "/api/video_saved");
        EXPECT_THAT(Titles(response), ElementsAre("Members", "Open"));
        EXPECT_TRUE(Parse(response)["items"][0]["saved"].Get<bool>());
        EXPECT_TRUE(Parse(Get(endpointHelper, "/api/video/" + S(open)))["saved"].Get<bool>());

        // They may no longer watch it: it isn't in what they saved or started.
        transaction.RunSqlStatement("DELETE FROM role_assignments WHERE person_id = $1::bigint", S(member));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_saved")), ElementsAre("Open"));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")), IsEmpty());
        // It's there again when they may.
        endpointHelper.GrantPermissionToPerson(transaction, member, "saved_gold");
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_saved")), ElementsAre("Members", "Open"));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")), ElementsAre("Members"));

        EXPECT_EQ(Post(endpointHelper, "/api/video_unsave", VideoBody(members)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_unsave", VideoBody(members)).code, 200);
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_saved")), ElementsAre("Open"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", "{}").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(999999)).code, 404);
    });
}

TEST(VideoSavedEndpointTest, AViewIsSavedRenamedAndDeleted) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SavedViews", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const auto save = [&](const std::string& body) {
            return Post(endpointHelper, "/api/video_saved_view_save", body);
        };
        EXPECT_EQ(save(R"({"name":"Mine","stack":"new"})").code, 401);
        EXPECT_EQ(Get(endpointHelper, "/api/video_saved_views").code, 401);
        EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_delete", R"({"id":1})").code, 401);

        endpointHelper.SignInAsNewPerson(transaction, "views-member@example.com");
        crow::response response =
            save(R"({"name":" Rope by Jenn ","stack":"instructor:3;category:1","search":"climb"})");
        ASSERT_EQ(response.code, 200) << response.body;
        const int64_t view = Parse(response)["id"].Get<int64_t>();
        EXPECT_EQ(save(R"({"name":"New this week","stack":"new;unwatched"})").code, 200);
        EXPECT_THAT(ViewNames(endpointHelper),
            ElementsAre("New this week=new;unwatched/", "Rope by Jenn=instructor:3;category:1/climb"));

        // A view may hold the Saved filter.
        response = save(R"({"name":"Saved rope","stack":"saved;category:1"})");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_THAT(ViewNames(endpointHelper), ElementsAre("New this week=new;unwatched/",
            "Rope by Jenn=instructor:3;category:1/climb", "Saved rope=saved;category:1/"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_delete",
            R"({"id":)" + S(Parse(response)["id"].Get<int64_t>()) + "}").code, 200);

        // Renamed, under the same ID.
        response = save(R"({"id":)" + S(view) + R"(,"name":"Rope","stack":"category:1"})");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Parse(response)["id"].Get<int64_t>(), view);
        EXPECT_THAT(ViewNames(endpointHelper),
            ElementsAre("New this week=new;unwatched/", "Rope=category:1/"));

        EXPECT_EQ(save(R"({"name":"Rope","stack":""})").code, 400);
        EXPECT_EQ(save(R"({"name":"","stack":""})").code, 400);
        response = save(R"({"name":"Bad","stack":"teacher:1"})");
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("teacher"));
        EXPECT_EQ(save(R"({"name":"Long","stack":"new;new;new;new;new;new;new"})").code, 400);
        // A search longer than any the library would take, and a name that isn't one line.
        response = save(R"({"name":"Wordy","stack":"new","search":")" + std::string(401, 'a') + R"("})");
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("search"));
        response = save(R"({"name":"Two\nlines","stack":"new"})");
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("character"));
        EXPECT_EQ(save(R"({"name":7,"stack":"new"})").code, 400);
        EXPECT_EQ(save(R"({"name":"Numbered","stack":"new","search":7})").code, 400);
        EXPECT_EQ(save("not json").code, 400);
        EXPECT_EQ(save(R"({"id":999999,"name":"Nothing","stack":""})").code, 404);
        EXPECT_EQ(save(R"({"id":0,"name":"Zero","stack":""})").code, 404);

        EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_delete", R"({"id":)" + S(view) + "}").code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_delete", R"({"id":)" + S(view) + "}").code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_delete", "{}").code, 400);
        EXPECT_THAT(ViewNames(endpointHelper), ElementsAre("New this week=new;unwatched/"));
    });
}

// What someone watched and saved is theirs alone. No route shows it to anyone
// else, an admin included.
TEST(VideoSavedEndpointTest, NobodyElseSeesItNotEvenAnAdmin) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SavedPrivate", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "private-owner@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, owner, "Watched by a member");
        FileVideo(transaction, testDb, video, {}, 0, { "Progression" });
        transaction.RunSqlStatement("UPDATE videos SET duration_ms = 1000");

        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "private-member@example.com");
        ASSERT_EQ(Post(endpointHelper, "/api/video_progress",
            VideoBody(video, R"("position_ms":950)")).code, 200);
        ASSERT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(video)).code, 200);
        crow::response response = Post(endpointHelper, "/api/video_saved_view_save",
            R"({"name":"The member's own view","stack":"unwatched"})");
        ASSERT_EQ(response.code, 200) << response.body;
        const int64_t view = Parse(response)["id"].Get<int64_t>();

        const auto seesNoneOfIt = [&](const char* who) {
            SCOPED_TRACE(who);
            // Their own lists are empty.
            EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_saved")), IsEmpty());
            EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_videos?stack=saved")), IsEmpty());
            EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")), IsEmpty());
            EXPECT_THAT(ViewNames(endpointHelper), IsEmpty());
            // The video shows as they left it themselves: not saved, not finished.
            for (const std::string& url : { std::string("/api/videos"),
                     "/api/video/" + S(video), std::string("/api/video_library_videos"),
                     std::string("/api/video_library_videos?stack=unwatched"),
                     std::string("/api/manage_videos") }) {
                const crow::response answer = Get(endpointHelper, url);
                if (url == "/api/manage_videos" && answer.code == 403) {
                    continue;
                }
                ASSERT_EQ(answer.code, 200) << url;
                const Json::Value body = Parse(answer);
                const Json::Value* items = nullptr;
                const Json::Value& shown = body.HasChild("items", &items) ? (*items)[0] : body;
                EXPECT_EQ(shown["title"].Get<std::string>(), "Watched by a member") << url;
                EXPECT_FALSE(shown["saved"].Get<bool>()) << url;
                EXPECT_FALSE(shown["finished"].Get<bool>()) << url;
                EXPECT_EQ(shown["position_ms"].Get<int64_t>(), 0) << url;
            }
            // Nothing takes a person's ID: one sent along is ignored.
            const std::string person = "person_id=" + S(member);
            EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_saved?" + person)), IsEmpty());
            EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue?" + person)), IsEmpty());
            EXPECT_THAT(Get(endpointHelper, "/api/video_saved_views?" + person).body,
                Not(HasSubstr("member's own view")));
            // The member's view can't be opened, renamed or deleted by its ID.
            EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_save",
                R"({"id":)" + S(view) + R"(,"name":"Taken","stack":""})").code, 404);
            EXPECT_EQ(Post(endpointHelper, "/api/video_saved_view_delete",
                R"({"id":)" + S(view) + "}").code, 404);
            // Unsaving and unmarking work on their own rows, never the member's.
            EXPECT_EQ(Post(endpointHelper, "/api/video_unsave",
                VideoBody(video, R"("person_id":)" + S(member))).code, 200);
            EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
                VideoBody(video, R"("watched":false,"person_id":)" + S(member))).code, 200);
        };

        endpointHelper.SignInAsNewPerson(transaction, "private-other@example.com");
        seesNoneOfIt("another member");
        SignInAsManager(endpointHelper, transaction, "private-manager@example.com");
        seesNoneOfIt("someone who manages videos");
        SignInAsAdmin(endpointHelper, transaction, testDb, "private-admin@example.com");
        seesNoneOfIt("an admin");

        // And the raw table editor has none of the three tables.
        for (const char* table : { "video_watches", "video_saves", "video_saved_views" }) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                "SELECT (SELECT count(*) FROM admin_top_level_tables WHERE name = $1) "
                "+ (SELECT count(*) FROM admin_nested_tables WHERE name = $1)", table), "0") << table;
        }
        // The member's rows are as they left them.
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT (SELECT count(*) FROM video_saves WHERE person_id = $1::bigint) || ',' || "
            "(SELECT position_ms || ':' || (finished_at IS NOT NULL) FROM video_watches "
            "WHERE person_id = $1::bigint) || ',' || "
            "(SELECT name FROM video_saved_views WHERE person_id = $1::bigint)", S(member)),
            "1,950:true,The member's own view");
    });
}

// Whoever the watch page opens a video for can keep their place in it: its
// owner and someone who manages videos, whatever its status or visibility.
TEST(VideoSavedEndpointTest, TheOwnerAndAManagerKeepTheirPlaceInAVideoOnlyTheyMayOpen) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SavedOwnOrManaged", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = endpointHelper.SignInAsNewPerson(transaction, "place-owner@example.com");
        const std::vector<int64_t> videos = {
            AddPlayableVideo(transaction, testDb, owner, "Draft", "public", "draft"),
            AddPlayableVideo(transaction, testDb, owner, "Archived", "signed_in", "archived"),
            AddPlayableVideo(transaction, testDb, owner, "By link", "link"),
        };
        const auto keepsTheirPlace = [&](const char* who) {
            for (int64_t video : videos) {
                SCOPED_TRACE(std::string(who) + ", video " + S(video));
                ASSERT_EQ(Get(endpointHelper, "/api/video/" + S(video)).code, 200);
                EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
                    VideoBody(video, R"("position_ms":1234)")).code, 200);
                EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(video)).code, 200);
                EXPECT_EQ(Get(endpointHelper,
                    "/api/video_library_next?video_id=" + S(video)).code, 200);
                Json::Value shown = Parse(Get(endpointHelper, "/api/video/" + S(video)));
                EXPECT_EQ(shown["position_ms"].Get<int64_t>(), 1234);
                EXPECT_TRUE(shown["saved"].Get<bool>());
                EXPECT_FALSE(shown["finished"].Get<bool>());
                EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
                    VideoBody(video, R"("watched":true)")).code, 200);
                shown = Parse(Get(endpointHelper, "/api/video/" + S(video)));
                EXPECT_TRUE(shown["finished"].Get<bool>());
            }
        };
        keepsTheirPlace("the owner");
        SignInAsManager(endpointHelper, transaction, "place-manager@example.com");
        keepsTheirPlace("someone who manages videos");

        // Anyone else is still told there is no such video.
        endpointHelper.SignInAsNewPerson(transaction, "place-member@example.com");
        for (int64_t video : videos) {
            SCOPED_TRACE(video);
            EXPECT_EQ(Get(endpointHelper, "/api/video/" + S(video)).code, 404);
            EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
                VideoBody(video, R"("position_ms":1234)")).code, 404);
            EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
                VideoBody(video, R"("watched":true)")).code, 404);
            EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(video)).code, 404);
            EXPECT_EQ(Get(endpointHelper,
                "/api/video_library_next?video_id=" + S(video)).code, 404);
        }
    });
}

class ClosedGate : public Video::WatchRoutesGate {
public:
    bool IsOpen(Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        return false;
    }
};

TEST(VideoSavedEndpointTest, ClosedWithTheWatchRoutes) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SavedClosed", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "closed-member@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, member, "Open");
        endpointHelper.GetWebApp().SetService<Video::WatchRoutesGate>(std::make_shared<ClosedGate>());
        EXPECT_EQ(Post(endpointHelper, "/api/video_progress",
            VideoBody(video, R"("position_ms":1)")).code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_save", VideoBody(video)).code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_unsave", VideoBody(video)).code, 404);
        EXPECT_EQ(Get(endpointHelper, "/api/video_saved").code, 404);
        EXPECT_EQ(Get(endpointHelper, "/api/video_saved_views").code, 404);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_watches"), "0");
    });
}

}  // namespace
}  // namespace Endpoints
