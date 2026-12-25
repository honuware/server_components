#include "endpoints/video_library.h"

#include <memory>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/video_library_settings.h"
#include "business_logic/video/watch_routes_gate.h"
#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_saves.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "sql_util/table_helpers/video_watches.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using namespace VideoTest;

// "name:count" of each group or suggestion in the answer.
std::vector<std::string> Described(const crow::response& response, const char* list) {
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> described;
    if (response.code != 200) {
        return described;
    }
    const Json::Value parsed = Parse(response);
    for (const Json::Value& item : parsed[list].GetArray()) {
        described.push_back(item["name"].Get<std::string>() + ":"
            + std::to_string(item["count"].Get<int64_t>()));
    }
    return described;
}

std::vector<std::string> Titles(const crow::response& response) {
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> titles;
    if (response.code != 200) {
        return titles;
    }
    const Json::Value parsed = Parse(response);
    for (const Json::Value& item : parsed["items"].GetArray()) {
        titles.push_back(item["title"].Get<std::string>());
    }
    return titles;
}

std::string S(int64_t id) { return std::to_string(id); }

struct Library {
    int64_t jenn = 0, pj = 0, rope = 0, fabric = 0, handstand = 0, secretTag = 0;
    int64_t jennRope = 0, pjRope = 0, hidden = 0;
};

// Jenn and PJ each teach a public rope video; PJ also teaches one for members
// only, with a tag and a category of its own.
Library MakeLibrary(Transaction& transaction, TestDatabaseUtil& testDb) {
    Library library;
    library.jenn = AddNamedPerson(transaction, testDb, "jenn@example.com", "Jenn", "Bruyer");
    library.pj = AddNamedPerson(transaction, testDb, "pj@example.com", "PJ", "Perry");
    library.rope = AddCategory(transaction, testDb, "Rope");
    library.fabric = AddCategory(transaction, testDb, "Fabric");
    const int64_t owner = AddPerson(transaction, testDb, "library-owner@example.com");
    library.jennRope = AddPlayableVideo(transaction, testDb, owner, "Jenn rope");
    FileVideo(transaction, testDb, library.jennRope, { library.jenn }, library.rope,
        { "Handstand", "Beginner Handstand Progression" });
    SetAddedAt(transaction, library.jennRope, "2026-03-10 12:00:00+00");
    library.pjRope = AddPlayableVideo(transaction, testDb, owner, "PJ rope");
    FileVideo(transaction, testDb, library.pjRope, { library.pj }, library.rope, { "Handstand" });
    SetAddedAt(transaction, library.pjRope, "2025-11-02 12:00:00+00");
    library.hidden = AddPlayableVideo(transaction, testDb, owner, "Members only flow");
    FileVideo(transaction, testDb, library.hidden, { library.pj }, library.fabric,
        { "Handstand", "Secret sequence" });
    SetAddedAt(transaction, library.hidden, "2026-04-02 12:00:00+00");
    LimitToPermission(transaction, testDb, library.hidden,
        AddPermission(transaction, testDb, "library_membership"));
    library.handstand = TagId(transaction, testDb, "Handstand");
    library.secretTag = TagId(transaction, testDb, "Secret sequence");
    return library;
}

// Open to a signed-out visitor as /api/videos is: GETs, so no CSRF token.
TEST(VideoLibraryEndpointTest, AVisitorBrowsesTheStackWithoutSigningIn) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryVisitor", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const Library library = MakeLibrary(transaction, testDb);
        const std::string stack = "stack=instructor:" + S(library.jenn) + "," + S(library.pj)
            + ";category:" + S(library.rope);
        for (const char* route : { "/api/video_library_groups", "/api/video_library_videos",
                 "/api/video_library_suggestions", "/api/video_library_continue",
                 "/api/video_library_next" }) {
            EXPECT_TRUE(PassesCsrfGuardWithoutToken(endpointHelper, crow::HTTPMethod::Get, route))
                << route;
        }

        crow::response response = Get(endpointHelper, "/api/video_library_groups?" + stack);
        EXPECT_EQ(Parse(response)["kind"].Get<std::string>(), "instructor");
        EXPECT_THAT(Described(response, "groups"), ElementsAre("Jenn Bruyer:1", "PJ Perry:1"));
        EXPECT_EQ(response.get_header_value("Cache-Control"), "private, no-store");
        response = Get(endpointHelper, "/api/video_library_groups?" + stack + "&open=" + S(library.pj));
        EXPECT_EQ(Parse(response)["kind"].Get<std::string>(), "category");
        EXPECT_THAT(Described(response, "groups"), ElementsAre("Rope:1"));
        response = Get(endpointHelper,
            "/api/video_library_groups?" + stack + "&open=" + S(library.pj) + ";" + S(library.rope));
        EXPECT_EQ(Parse(response)["kind"].Get<std::string>(), "year");
        EXPECT_THAT(Described(response, "groups"), ElementsAre("2025:1"));
        response = Get(endpointHelper, "/api/video_library_groups?year=2026");
        EXPECT_EQ(Parse(response)["kind"].Get<std::string>(), "month");
        EXPECT_THAT(Described(response, "groups"), ElementsAre("3:1"));

        response = Get(endpointHelper, "/api/video_library_videos?" + stack + "&page_size=1");
        EXPECT_THAT(Titles(response), ElementsAre("Jenn rope"));
        const Json::Value body = Parse(response);
        EXPECT_EQ(body["total"].Get<int64_t>(), 2);
        const Json::Value& video = body["items"][0];
        EXPECT_EQ(video["instructors"][0]["name"].Get<std::string>(), "Jenn Bruyer");
        EXPECT_EQ(video["instructors"][0]["person_id"].Get<int64_t>(), library.jenn);
        EXPECT_EQ(video["category"]["name"].Get<std::string>(), "Rope");
        EXPECT_EQ(video["tags"].GetArray().size(), 2u);
        EXPECT_EQ(video["added_at"].Get<int64_t>(), 1773144000000000);
        // Signed out there is no saved, finished or position to give.
        const Json::Value* field = nullptr;
        EXPECT_FALSE(video.HasChild("saved", &field));
        EXPECT_FALSE(video.HasChild("position_ms", &field));
        EXPECT_THAT(Titles(Get(endpointHelper,
            "/api/video_library_videos?" + stack + "&page=2&page_size=1")), ElementsAre("PJ rope"));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_videos?search=pj%20rope")),
            ElementsAre("PJ rope"));
        EXPECT_THAT(Titles(Get(endpointHelper,
            "/api/video_library_videos?year=2026&month=3&day=10")), ElementsAre("Jenn rope"));

        // After the tag "Handstand", a second Tag level is offered what's left.
        response = Get(endpointHelper,
            "/api/video_library_suggestions?kind=tag&stack=tag:" + S(library.handstand));
        EXPECT_THAT(Described(response, "items"), ElementsAre("Beginner Handstand Progression:1"));
        EXPECT_EQ(Parse(response)["total"].Get<int64_t>(), 1);
        response = Get(endpointHelper, "/api/video_library_suggestions?kind=tag&text=hand&limit=1");
        EXPECT_THAT(Described(response, "items"), ElementsAre("Handstand:2"));
        EXPECT_EQ(Parse(response)["total"].Get<int64_t>(), 2);

        // Nothing to continue, signed out.
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")), IsEmpty());
    });
}

// No group, count or suggestion tells a caller about a video they may not watch.
TEST(VideoLibraryEndpointTest, AVideoTheCallerMayNotWatchIsInNoAnswer) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryHidden", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const Library library = MakeLibrary(transaction, testDb);
        const std::string instructors =
            "stack=instructor:" + S(library.jenn) + "," + S(library.pj);
        const auto nothingOfIt = [&](const char* who) {
            SCOPED_TRACE(who);
            EXPECT_THAT(Described(Get(endpointHelper, "/api/video_library_groups?" + instructors),
                "groups"), ElementsAre("Jenn Bruyer:1", "PJ Perry:1"));
            EXPECT_THAT(Described(Get(endpointHelper, "/api/video_library_groups"), "groups"),
                ElementsAre("2026:1", "2025:1"));
            for (const char* kind : { "tag", "category", "instructor" }) {
                const crow::response response = Get(endpointHelper,
                    std::string("/api/video_library_suggestions?kind=") + kind);
                EXPECT_THAT(response.body, Not(HasSubstr("Secret"))) << kind;
                EXPECT_THAT(response.body, Not(HasSubstr("Fabric"))) << kind;
                EXPECT_EQ(Parse(response)["total"].Get<int64_t>(), std::string(kind) == "category" ? 1 : 2);
            }
            EXPECT_THAT(Described(Get(endpointHelper,
                "/api/video_library_suggestions?kind=tag&text=secret"), "items"), IsEmpty());
            const crow::response videos = Get(endpointHelper, "/api/video_library_videos");
            EXPECT_EQ(Parse(videos)["total"].Get<int64_t>(), 2);
            EXPECT_THAT(videos.body, Not(HasSubstr("Members only")));
            EXPECT_EQ(Parse(Get(endpointHelper,
                "/api/video_library_videos?search=members"))["total"].Get<int64_t>(), 0);
            // Its tag and its category are answered as ones that don't exist.
            crow::response refused = Get(endpointHelper,
                "/api/video_library_groups?stack=tag:" + S(library.secretTag));
            EXPECT_EQ(refused.code, 400);
            EXPECT_THAT(refused.body, HasSubstr("There is no tag " + S(library.secretTag)));
            refused = Get(endpointHelper,
                "/api/video_library_videos?stack=category:" + S(library.fabric));
            EXPECT_EQ(refused.code, 400);
            EXPECT_EQ(Get(endpointHelper,
                "/api/video_library_next?video_id=" + S(library.hidden)).code, 404);
        };

        nothingOfIt("a signed-out visitor");
        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "library-member@example.com");
        nothingOfIt("a member without the permission");

        endpointHelper.GrantPermissionToPerson(transaction, member, "library_membership");
        EXPECT_THAT(Described(Get(endpointHelper, "/api/video_library_groups?" + instructors),
            "groups"), ElementsAre("Jenn Bruyer:1", "PJ Perry:2"));
        EXPECT_THAT(Described(Get(endpointHelper,
            "/api/video_library_suggestions?kind=tag&text=secret"), "items"),
            ElementsAre("Secret sequence:1"));
        EXPECT_EQ(Get(endpointHelper,
            "/api/video_library_groups?stack=tag:" + S(library.secretTag)).code, 200);
    });
}

TEST(VideoLibraryEndpointTest, AnUnknownKindIdOrDateIsA400ThatNamesIt) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryRefused", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const Library library = MakeLibrary(transaction, testDb);
        const std::string tag = "tag:" + S(library.handstand);
        const std::vector<std::pair<std::string, std::string>> refused = {
            { "/api/video_library_groups?stack=teacher:1", "teacher" },
            { "/api/video_library_groups?stack=tag:abc", "abc" },
            { "/api/video_library_groups?stack=tag:999999", "There is no tag 999999" },
            { "/api/video_library_videos?stack=new:4", "takes no choices" },
            { "/api/video_library_videos?stack=" + tag + ";" + tag + ";" + tag + ";" + tag + ";" + tag
                  + ";" + tag + ";" + tag, "6 filters" },
            { "/api/video_library_groups?stack=" + tag + "&open=5", "opened group 5" },
            { "/api/video_library_groups?month=3", "month" },
            { "/api/video_library_videos?year=2026&month=2&day=30", "no such day" },
            { "/api/video_library_videos?year=twenty", "year" },
            { "/api/video_library_videos?page=0", "page" },
            { "/api/video_library_videos?page_size=101", "page_size" },
            { "/api/video_library_videos?search=" + std::string(101, 'a'), "100 characters" },
            { "/api/video_library_suggestions?kind=date", "kind" },
            { "/api/video_library_suggestions", "kind" },
            { "/api/video_library_suggestions?kind=tag&limit=51", "limit" },
            { "/api/video_library_suggestions?kind=tag&text=" + std::string(101, 'a'), "100 characters" },
            { "/api/video_library_next", "video_id" },
            { "/api/video_library_next?video_id=x", "video_id" },
        };
        for (const auto& [url, names] : refused) {
            const crow::response response = Get(endpointHelper, url);
            EXPECT_EQ(response.code, 400) << url;
            EXPECT_THAT(response.body, HasSubstr(names)) << url;
        }
    });
}

// The app's own settings: the studio's time zone and how long a video is new.
class PacificAndTwoDays : public Video::VideoLibrarySettingsSource {
public:
    Video::VideoLibrarySettings Read(
        Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        Video::VideoLibrarySettings settings;
        settings.timeZone = "America/Los_Angeles";
        settings.newVideoDays = 2;
        return settings;
    }
};

class ClosedGate : public Video::WatchRoutesGate {
public:
    bool IsOpen(Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        return false;
    }
};

TEST(VideoLibraryEndpointTest, TheAppSaysTheTimeZoneAndHowLongAVideoIsNew) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibrarySettings", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "settings-owner@example.com");
        SetAddedAt(transaction, AddPlayableVideo(transaction, testDb, owner, "Midnight"),
            "2026-01-01 03:00:00+00");
        const int64_t recent = AddPlayableVideo(transaction, testDb, owner, "Three days ago");
        transaction.RunSqlStatement(
            "UPDATE videos SET added_at = now_us() - 3 * 86400000000::bigint WHERE id = $1::bigint",
            S(recent));

        // Without a source: UTC, and new for five days.
        EXPECT_THAT(Described(Get(endpointHelper,
            "/api/video_library_groups?year=2026&month=1"), "groups"), ElementsAre("1:1"));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_videos?stack=new")),
            ElementsAre("Three days ago"));

        endpointHelper.GetWebApp().SetService<Video::VideoLibrarySettingsSource>(
            std::make_shared<PacificAndTwoDays>());
        EXPECT_THAT(Described(Get(endpointHelper,
            "/api/video_library_groups?year=2025&month=12"), "groups"), ElementsAre("31:1"));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_videos?stack=new")), IsEmpty());

        // Closed with the watch routes, to everyone.
        endpointHelper.GetWebApp().SetService<Video::WatchRoutesGate>(std::make_shared<ClosedGate>());
        for (const char* route : { "/api/video_library_groups", "/api/video_library_videos",
                 "/api/video_library_suggestions?kind=tag", "/api/video_library_continue",
                 "/api/video_library_next?video_id=1" }) {
            EXPECT_EQ(Get(endpointHelper, route).code, 404) << route;
        }
    });
}

TEST(VideoLibraryEndpointTest, HaventWatchedContinueAndNextForSomeoneSignedIn) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibrarySignedIn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const Library library = MakeLibrary(transaction, testDb);
        TableHelpers::VideoTags(testDb.GetDatabaseHelper()).SaveOrder(
            transaction, library.handstand, { library.pjRope, library.hidden, library.jennRope });
        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "signed-in@example.com");
        TableHelpers::VideoWatches watches(testDb.GetDatabaseHelper());
        watches.SaveProgress(transaction, member, library.jennRope, 4000, false);
        watches.SaveProgress(transaction, member, library.pjRope, 9000, true);

        // The tag's order, and each video with what this person did with it.
        crow::response response =
            Get(endpointHelper, "/api/video_library_videos?stack=tag:" + S(library.handstand));
        EXPECT_THAT(Titles(response), ElementsAre("PJ rope", "Jenn rope"));
        const Json::Value body = Parse(response);
        EXPECT_TRUE(body["items"][0]["finished"].Get<bool>());
        EXPECT_FALSE(body["items"][1]["finished"].Get<bool>());
        EXPECT_EQ(body["items"][1]["position_ms"].Get<int64_t>(), 4000);
        EXPECT_FALSE(body["items"][1]["saved"].Get<bool>());

        // Haven't Watched leaves out the finished one; the started one still counts.
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_videos?stack=unwatched")),
            ElementsAre("Jenn rope"));
        EXPECT_THAT(Titles(Get(endpointHelper, "/api/video_library_continue")),
            ElementsAre("Jenn rope"));

        // Saved keeps what this person saved, and takes no IDs.
        TableHelpers::VideoSaves(testDb.GetDatabaseHelper())
            .Save(transaction, member, library.pjRope);
        response = Get(endpointHelper, "/api/video_library_videos?stack=saved");
        EXPECT_THAT(Titles(response), ElementsAre("PJ rope"));
        EXPECT_TRUE(Parse(response)["items"][0]["saved"].Get<bool>());
        response = Get(endpointHelper, "/api/video_library_videos?stack=saved:1");
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("The saved filter takes no choices."));

        // The next under the tag skips the one this person may not watch.
        response = Get(endpointHelper, "/api/video_library_next?video_id=" + S(library.pjRope));
        ASSERT_EQ(response.code, 200) << response.body;
        Json::Value next = Parse(response);
        ASSERT_EQ(next["items"].GetArray().size(), 1u);
        EXPECT_EQ(next["items"][0]["tag"]["name"].Get<std::string>(), "Handstand");
        EXPECT_EQ(next["items"][0]["video"]["title"].Get<std::string>(), "Jenn rope");
        EXPECT_EQ(next["items"][0]["video"]["position_ms"].Get<int64_t>(), 4000);
        response = Get(endpointHelper, "/api/video_library_next?video_id=" + S(library.jennRope)
            + "&tag_id=" + S(library.handstand));
        next = Parse(response);
        ASSERT_EQ(next["items"].GetArray().size(), 1u);
        EXPECT_TRUE(next["items"][0]["video"].IsNull());
    });
}

// /api/videos, /api/video/<id> and the managing list give how a video is filed:
// names only, never anything else about a person.
TEST(VideoLibraryEndpointTest, TheVideoRoutesGiveInstructorsCategoryAndTagsByNameOnly) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryFields", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const Library library = MakeLibrary(transaction, testDb);
        const auto check = [&](const Json::Value& video, bool signedIn) {
            EXPECT_EQ(video["instructors"][0]["name"].Get<std::string>(), "Jenn Bruyer");
            EXPECT_EQ(video["instructors"][0].GetChildren().size(), 2u);
            EXPECT_EQ(video["category"]["id"].Get<int64_t>(), library.rope);
            EXPECT_EQ(video["tags"][0]["name"].Get<std::string>(), "Beginner Handstand Progression");
            EXPECT_EQ(video["added_at"].Get<int64_t>(), 1773144000000000);
            const Json::Value* field = nullptr;
            EXPECT_EQ(video.HasChild("saved", &field), signedIn);
            EXPECT_EQ(video.HasChild("finished", &field), signedIn);
            EXPECT_EQ(video.HasChild("position_ms", &field), signedIn);
        };
        const auto find = [&](const crow::response& response) {
            const Json::Value parsed = Parse(response);
            for (const Json::Value& item : parsed["items"].GetArray()) {
                if (item["id"].Get<int64_t>() == library.jennRope) {
                    return item;
                }
            }
            ADD_FAILURE() << "the video isn't listed: " << response.body;
            return Json::Value();
        };
        const std::string one = "/api/video/" + S(library.jennRope);

        crow::response list = Get(endpointHelper, "/api/videos");
        check(find(list), false);
        check(Parse(Get(endpointHelper, one)), false);
        EXPECT_THAT(list.body, Not(HasSubstr("@example.com")));
        EXPECT_THAT(Get(endpointHelper, one).body, Not(HasSubstr("@example.com")));

        const int64_t manager = SignInAsManager(endpointHelper, transaction, "fields-manager@example.com");
        TableHelpers::VideoWatches(testDb.GetDatabaseHelper())
            .SaveProgress(transaction, manager, library.jennRope, 1234, false);
        list = Get(endpointHelper, "/api/videos");
        check(find(list), true);
        EXPECT_EQ(find(list)["position_ms"].Get<int64_t>(), 1234);
        check(Parse(Get(endpointHelper, one)), true);
        const crow::response managed = Get(endpointHelper, "/api/manage_videos");
        check(find(managed), true);
        EXPECT_THAT(managed.body, Not(HasSubstr("@example.com")));
        // A video with nothing filed has empty lists and no category.
        const int64_t bare = AddPlayableVideo(transaction, testDb, manager, "Bare");
        const Json::Value video = Parse(Get(endpointHelper, "/api/video/" + S(bare)));
        EXPECT_TRUE(video["instructors"].GetArray().empty());
        EXPECT_TRUE(video["category"].IsNull());
        EXPECT_TRUE(video["tags"].GetArray().empty());
        EXPECT_TRUE(video["added_at"].IsNull());
    });
}

}  // namespace
}  // namespace Endpoints
