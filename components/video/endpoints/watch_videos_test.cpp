#include "endpoints/watch_videos.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/effective_permissions_provider.h"
#include "business_logic/video/share_link_gate.h"
#include "business_logic/video/share_link_service.h"
#include "business_logic/video/watch_routes_gate.h"
#include "endpoints/register_video_endpoints.h"
#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/test_clock.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::UnorderedElementsAre;
using namespace VideoTest;

std::vector<std::string> ListedTitles(const crow::response& response) {
    std::vector<std::string> titles;
    const Json::Value body = Parse(response);
    for (const Json::Value& item : body["items"].Get<Json::JsonArray>()) {
        titles.push_back(item["title"].Get<std::string>());
    }
    EXPECT_EQ(body["total"].Get<int64_t>(), static_cast<int64_t>(titles.size()));
    return titles;
}

std::string VideoUrl(int64_t id) { return "/api/video/" + std::to_string(id); }

std::string TokenBody(const std::string& token) {
    return Json::Value(Json::JsonObject{ { "token", Json::Value(token) } }).ToString();
}

// ---- GET /api/videos ----

TEST(VideoEndpointTest, TheListHoldsWhatTheCallerMayWatch) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosList", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "list-owner@example.com");
        for (const char* visibility : { "public", "signed_in", "permission", "link", "private" }) {
            const int64_t id = AddPlayableVideo(transaction, testDb, owner, visibility, visibility);
            AddPlayableVideo(transaction, testDb, owner, std::string(visibility) + " draft", visibility, "draft");
            if (std::string(visibility) == "permission") {
                TableHelpers::VideoAccessPermissions(testDb.GetDatabaseHelper())
                    .AddPermission(transaction, id, AddPermission(transaction, testDb, "list_gold"));
            }
        }
        const crow::response signedOut = Get(endpointHelper, "/api/videos");
        EXPECT_EQ(signedOut.code, 200);
        EXPECT_THAT(ListedTitles(signedOut), UnorderedElementsAre("public"));

        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "list-member@example.com");
        EXPECT_THAT(ListedTitles(Get(endpointHelper, "/api/videos")),
            UnorderedElementsAre("public", "signed_in"));
        endpointHelper.GrantPermissionToPerson(transaction, member, "list_gold");
        EXPECT_THAT(ListedTitles(Get(endpointHelper, "/api/videos")),
            UnorderedElementsAre("public", "signed_in", "permission"));

        // Never a `link` one, nor a draft, even for those who could open them.
        SignInAsManager(endpointHelper, transaction, "list-manager@example.com");
        EXPECT_THAT(ListedTitles(Get(endpointHelper, "/api/videos")),
            UnorderedElementsAre("public", "signed_in", "permission", "private"));
        SignInAsAdmin(endpointHelper, transaction, testDb, "list-admin@example.com");
        EXPECT_THAT(ListedTitles(Get(endpointHelper, "/api/videos")),
            UnorderedElementsAre("public", "signed_in", "permission", "private"));
    });
}

TEST(VideoEndpointTest, TheListComesInPages) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideosPages", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "pages-owner@example.com");
        for (int i = 1; i <= 21; ++i) {
            const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Video " + std::to_string(i));
            transaction.RunSqlStatement(
                "UPDATE videos SET created_at = $2::bigint WHERE id = $1::bigint",
                std::to_string(id), std::to_string(i));
        }
        auto page = [&](const std::string& query) { return Parse(Get(endpointHelper, "/api/videos" + query)); };
        const Json::Value first = page("");
        EXPECT_EQ(first["items"].Get<Json::JsonArray>().size(), 20u);
        EXPECT_EQ(first["total"].Get<int64_t>(), 21);
        EXPECT_EQ(first["items"][0]["title"].Get<std::string>(), "Video 21");

        const Json::Value second = page("?page=2&page_size=5");
        EXPECT_EQ(second["items"].Get<Json::JsonArray>().size(), 5u);
        EXPECT_EQ(second["items"][0]["title"].Get<std::string>(), "Video 16");
        const Json::Value past = page("?page=9");
        EXPECT_TRUE(past["items"].Get<Json::JsonArray>().empty());
        EXPECT_EQ(past["total"].Get<int64_t>(), 21);

        for (const char* query : { "?page=0", "?page=-1", "?page=x", "?page=", "?page_size=0",
                 "?page_size=101", "?page_size=1.5", "?page=99999999999999999999" }) {
            EXPECT_EQ(Get(endpointHelper, std::string("/api/videos") + query).code, 400) << query;
        }
    });
}

// ---- GET /api/video/<int> ----

TEST(VideoEndpointTest, OneVideoWithItsPlayback) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoOne", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "one-owner@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "2024");
        TableHelpers::Videos(testDb.GetDatabaseHelper()).UpdateVideo(
            transaction, id, { { "description", "A <b>slow</b> one" }, { "duration_ms", "61000" } });
        const int64_t poster = AddPoster(transaction, testDb, id);

        crow::response response = Get(endpointHelper, VideoUrl(id));
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(response.get_header_value("Cache-Control"), "private, no-store");
        const Json::Value body = Parse(response);
        EXPECT_EQ(body["id"].Get<int64_t>(), id);
        // Text stays text, digits or not.
        EXPECT_EQ(body["title"].Get<std::string>(), "2024");
        EXPECT_EQ(body["description"].Get<std::string>(), "A <b>slow</b> one");
        EXPECT_EQ(body["duration_ms"].Get<int64_t>(), 61000);
        EXPECT_EQ(body["poster_photo_id"].Get<int64_t>(), poster);
        EXPECT_EQ(body["visibility"].Get<std::string>(), "public");
        EXPECT_EQ(body["playback"]["kind"].Get<std::string>(), "youtube");
        EXPECT_EQ(body["playback"]["youtube_id"].Get<std::string>(), "00123456789");
        EXPECT_TRUE(body["playback"]["url"].IsNull());
        EXPECT_TRUE(body["playback"]["mime_type"].IsNull());
    });
}

TEST(VideoEndpointTest, AHostileStoredAddressIsNotSent) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoHostile", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "hostile-owner@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Hostile");
        transaction.RunSqlStatement(
            "UPDATE video_sources SET provider = 'file', external_ref = 'javascript:alert(1)//a.mp4'");
        const crow::response response = Get(endpointHelper, VideoUrl(id));
        ASSERT_EQ(response.code, 200);
        EXPECT_THAT(response.body, Not(HasSubstr("javascript")));
        const Json::Value body = Parse(response);
        EXPECT_EQ(body["playback"]["kind"].Get<std::string>(), "none");
        EXPECT_TRUE(body["playback"]["url"].IsNull());
        EXPECT_TRUE(body["duration_ms"].IsNull());
        EXPECT_TRUE(body["poster_photo_id"].IsNull());
    });
}

// Not allowed and not there are one answer, to the byte.
TEST(VideoEndpointTest, AVideoTheCallerMayNotSeeIsNotThere) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoHidden", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "hidden-owner@example.com");
        std::vector<int64_t> hidden = {
            AddPlayableVideo(transaction, testDb, owner, "Hidden", "private"),
            AddPlayableVideo(transaction, testDb, owner, "Hidden", "link"),
            AddPlayableVideo(transaction, testDb, owner, "Hidden", "permission"),
            AddPlayableVideo(transaction, testDb, owner, "Hidden", "public", "draft"),
            AddPlayableVideo(transaction, testDb, owner, "Hidden", "public", "archived"),
        };
        const int64_t membersOnly = AddPlayableVideo(transaction, testDb, owner, "Members", "signed_in");
        auto expectHidden = [&]() {
            const crow::response missing = Get(endpointHelper, VideoUrl(membersOnly + 1000));
            EXPECT_EQ(missing.code, 404);
            EXPECT_NE(missing.body, "");
            for (int64_t id : hidden) {
                const crow::response response = Get(endpointHelper, VideoUrl(id));
                EXPECT_EQ(response.code, 404);
                EXPECT_EQ(response.body, missing.body);
                EXPECT_EQ(response.headers.size(), missing.headers.size());
            }
        };
        hidden.push_back(membersOnly);
        expectHidden();

        hidden.pop_back();
        endpointHelper.SignInAsNewPerson(transaction, "hidden-member@example.com");
        EXPECT_EQ(Get(endpointHelper, VideoUrl(membersOnly)).code, 200);
        expectHidden();

        SignInAsManager(endpointHelper, transaction, "hidden-manager@example.com");
        for (int64_t id : hidden) {
            EXPECT_EQ(Get(endpointHelper, VideoUrl(id)).code, 200);
        }
    });
}

TEST(VideoEndpointTest, TheOwnerSeesTheirOwnDraft) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoOwner", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = endpointHelper.SignInAsNewPerson(transaction, "draft-owner@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Mine", "private", "draft");
        EXPECT_EQ(Get(endpointHelper, VideoUrl(id)).code, 200);
        SignOut(endpointHelper);
        EXPECT_EQ(Get(endpointHelper, VideoUrl(id)).code, 404);
    });
}

class EverybodyHolds : public Video::EffectivePermissionsProvider {
public:
    explicit EverybodyHolds(int64_t permissionId) : permissionId_(permissionId) {}
    std::vector<int64_t> GetEffectivePermissionIds(
        Transaction&, DatabaseHelper, int64_t) const override { return { permissionId_ }; }

private:
    int64_t permissionId_;
};

TEST(VideoEndpointTest, TheAppsPermissionsProviderIsAsked) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoProvider", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "provider-owner@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Gold", "permission");
        const int64_t gold = AddPermission(transaction, testDb, "membership_gold");
        TableHelpers::VideoAccessPermissions(testDb.GetDatabaseHelper()).AddPermission(transaction, id, gold);
        endpointHelper.SignInAsNewPerson(transaction, "provider-member@example.com");
        EXPECT_EQ(Get(endpointHelper, VideoUrl(id)).code, 404);
        endpointHelper.GetWebApp().SetService<Video::EffectivePermissionsProvider>(
            std::make_shared<EverybodyHolds>(gold));
        EXPECT_EQ(Get(endpointHelper, VideoUrl(id)).code, 200);
        EXPECT_THAT(ListedTitles(Get(endpointHelper, "/api/videos")), ElementsAre("Gold"));
    });
}

// ---- POST /api/video_by_share ----

TEST(VideoEndpointTest, AShareLinkOpensItsVideoSignedOut) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareOpen", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "by-share-owner@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Shared", "link");
        const std::string token = Video::ShareLinkService(testDb.GetDatabaseHelper())
            .Create(transaction, id, 0, owner)->token;

        EXPECT_EQ(Get(endpointHelper, VideoUrl(id)).code, 404);
        const crow::response response = Post(endpointHelper, "/api/video_by_share", TokenBody(token));
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_THAT(response.body, Not(HasSubstr(token)));
        // The same body as the video's own route gives someone who may see it.
        SignInAsManager(endpointHelper, transaction, "by-share-manager@example.com");
        // which also says what that person saved and watched: a share link has nobody to say it of.
        std::string theirs = Get(endpointHelper, VideoUrl(id)).body;
        for (const std::string own : { "\"finished\":false,", "\"position_ms\":0,", "\"saved\":false," }) {
            const size_t at = theirs.find(own);
            ASSERT_NE(at, std::string::npos) << own;
            theirs.erase(at, own.size());
        }
        EXPECT_EQ(response.body, theirs);
    });
}

TEST(VideoEndpointTest, ALinkThatDoesNotWorkSaysNoMoreThanAMissingVideo) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareRefused", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Video::ShareLinkService links(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "refused-owner@example.com");
        const int64_t shared = AddPlayableVideo(transaction, testDb, owner, "Shared", "link");
        const int64_t privateVideo = AddPlayableVideo(transaction, testDb, owner, "Private", "private");
        const int64_t draft = AddPlayableVideo(transaction, testDb, owner, "Draft", "link", "draft");
        const int64_t archived = AddPlayableVideo(transaction, testDb, owner, "Archived", "link", "archived");

        const auto revoked = links.Create(transaction, shared, 0, owner);
        links.Revoke(transaction, revoked->id);
        std::string expired;
        {
            ScopedTestClock longAgo(transaction, "2020-01-01T00:00:00Z");
            expired = links.Create(transaction, shared, 1, owner)->token;
        }
        const crow::response missing = Get(endpointHelper, VideoUrl(archived + 1000));
        for (const std::string& token : std::vector<std::string>{
                 "unknown", revoked->token, expired,
                 links.Create(transaction, privateVideo, 0, owner)->token,
                 links.Create(transaction, draft, 0, owner)->token,
                 links.Create(transaction, archived, 0, owner)->token }) {
            const crow::response response = Post(endpointHelper, "/api/video_by_share", TokenBody(token));
            EXPECT_EQ(response.code, 404);
            EXPECT_EQ(response.body, missing.body);
            EXPECT_EQ(response.headers.size(), missing.headers.size());
        }
        for (const char* body : { "", "not json", "[]", "\"text\"", "{}", R"({"token":""})",
                 R"({"token":5})", R"({"token":null})" }) {
            EXPECT_EQ(Post(endpointHelper, "/api/video_by_share", body).code, 400) << body;
        }
    });
}

TEST(VideoEndpointTest, TooManyWrongTokensFromOneAddressAreRefused) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ShareLimit", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecretTest(Video::kShareLinkMaxFailuresPerIpSetting, "3");
        const int64_t owner = AddPerson(transaction, testDb, "limit-owner@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Shared", "link");
        const std::string token = Video::ShareLinkService(testDb.GetDatabaseHelper())
            .Create(transaction, id, 0, owner)->token;
        auto post = [&](const std::string& sent, const std::string& ip) {
            return Post(endpointHelper, "/api/video_by_share", TokenBody(sent), ip).code;
        };
        // Links that work never count, however many times they are opened.
        for (int i = 0; i < 5; ++i) {
            EXPECT_EQ(post(token, "203.0.113.9"), 200);
        }
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(post("wrong", "203.0.113.9"), 404);
        }
        EXPECT_EQ(post("wrong", "203.0.113.9"), 429);
        EXPECT_EQ(post(token, "203.0.113.9"), 429);
        EXPECT_EQ(post(token, "203.0.113.10"), 200);
    });
}

// ---- closed by the app ----

// An app's gate that goes by a setting of its own, as a studio's hidden videos
// page does.
class OpenWhenTheSettingSays : public Video::WatchRoutesGate {
public:
    static constexpr const char* kSetting = "test_show_videos_page";
    bool IsOpen(
        Transaction& transaction, DatabaseHelper, Secrets::SecretsHelperPtr secrets) const override {
        return secrets->LookupSecret(transaction, kSetting) == "true";
    }
};

class GateThatThrows : public Video::WatchRoutesGate {
public:
    bool IsOpen(Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        throw std::runtime_error("the setting could not be read");
    }
};

// Every video here is one its own rule would show.
TEST(VideoEndpointTest, AnAppCanCloseTheWatchRoutes) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchClosed", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetWebApp().SetService<Video::WatchRoutesGate>(
            std::make_shared<OpenWhenTheSettingSays>());
        auto show = [&](const char* value) {
            endpointHelper.GetSecretsHelper()->AddSecretTest(OpenWhenTheSettingSays::kSetting, value);
        };
        const int64_t owner = AddPerson(transaction, testDb, "closed-owner@example.com");
        const int64_t open = AddPlayableVideo(transaction, testDb, owner, "Open to all");
        const int64_t shared = AddPlayableVideo(transaction, testDb, owner, "Shared", "link");
        const std::string token = Video::ShareLinkService(testDb.GetDatabaseHelper())
            .Create(transaction, shared, 0, owner)->token;

        show("true");
        EXPECT_THAT(ListedTitles(Get(endpointHelper, "/api/videos")), ElementsAre("Open to all"));
        EXPECT_EQ(Get(endpointHelper, VideoUrl(open)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_by_share", TokenBody(token)).code, 200);
        const crow::response missing = Get(endpointHelper, VideoUrl(shared + 1000));
        ASSERT_EQ(missing.code, 404);

        // Closed, with no restart: the same 404 for everything, even a request
        // that would be a 400.
        show("false");
        auto expectNotThere = [&](const crow::response& response, const char* who) {
            EXPECT_EQ(response.code, 404) << who;
            EXPECT_EQ(response.body, missing.body) << who;
            EXPECT_EQ(response.headers.size(), missing.headers.size()) << who;
        };
        auto expectClosed = [&](const char* who) {
            expectNotThere(Get(endpointHelper, "/api/videos"), who);
            expectNotThere(Get(endpointHelper, "/api/videos?page=0"), who);
            expectNotThere(Get(endpointHelper, VideoUrl(open)), who);
            expectNotThere(Get(endpointHelper, VideoUrl(shared + 1000)), who);
            for (const std::string& body : { TokenBody(token), TokenBody("unknown"), std::string("not json") }) {
                expectNotThere(Post(endpointHelper, "/api/video_by_share", body), who);
            }
        };
        expectClosed("signed out");
        endpointHelper.SignInAsNewPerson(transaction, "closed-member@example.com");
        expectClosed("a member");
        SignInAsManager(endpointHelper, transaction, "closed-manager@example.com");
        expectClosed("a manager");
        // Managing goes on, so a site can add its videos before it shows them.
        EXPECT_EQ(Get(endpointHelper, "/api/manage_videos").code, 200);

        show("true");
        EXPECT_EQ(Get(endpointHelper, VideoUrl(open)).code, 200);
    });
}

// Whoever opens a good link while the page is hidden isn't guessing.
TEST(VideoEndpointTest, AClosedShareRouteCountsNoFailure) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchClosedCount", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecretTest(Video::kShareLinkMaxFailuresPerIpSetting, "2");
        endpointHelper.GetSecretsHelper()->AddSecretTest(OpenWhenTheSettingSays::kSetting, "false");
        endpointHelper.GetWebApp().SetService<Video::WatchRoutesGate>(
            std::make_shared<OpenWhenTheSettingSays>());
        const int64_t owner = AddPerson(transaction, testDb, "closed-count@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Shared", "link");
        const std::string token = Video::ShareLinkService(testDb.GetDatabaseHelper())
            .Create(transaction, id, 0, owner)->token;
        auto open = [&]() {
            return Post(endpointHelper, "/api/video_by_share", TokenBody(token), "203.0.113.20").code;
        };
        for (int i = 0; i < 4; ++i) {
            EXPECT_EQ(open(), 404);
        }
        endpointHelper.GetSecretsHelper()->AddSecretTest(OpenWhenTheSettingSays::kSetting, "true");
        EXPECT_EQ(open(), 200);
    });
}

TEST(VideoEndpointTest, AGateThatFailsShowsNoVideo) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("WatchGateFails", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "gate-fails@example.com");
        const int64_t id = AddPlayableVideo(transaction, testDb, owner, "Open to all");
        endpointHelper.GetWebApp().SetService<Video::WatchRoutesGate>(
            std::make_shared<GateThatThrows>());
        for (const std::string& url : { std::string("/api/videos"), VideoUrl(id) }) {
            const crow::response response = Get(endpointHelper, url);
            EXPECT_EQ(response.code, 500) << url;
            EXPECT_THAT(response.body, Not(HasSubstr("Open to all"))) << url;
        }
    });
}

// ---- without a CSRF token ----

// Someone opening a link may be signed out, and so has no token to send.
TEST(VideoEndpointTest, NoWatchingRouteNeedsACsrfToken) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoCsrf", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const auto post = crow::HTTPMethod::Post;
        const auto get = crow::HTTPMethod::Get;
        EXPECT_TRUE(PassesCsrfGuardWithoutToken(endpointHelper, post, "/api/video_by_share"));
        EXPECT_TRUE(PassesCsrfGuardWithoutToken(endpointHelper, get, "/api/videos"));
        EXPECT_TRUE(PassesCsrfGuardWithoutToken(endpointHelper, get, "/api/video/1"));
        // The exemption is that one path's, not everything like it.
        EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, post, "/api/video_by_share/x"));
    });
}

// Registering twice adds nothing: Crow refuses a route it already has.
TEST(VideoEndpointTest, RegisteringAgainIsHarmless) {
    ServerConfigScope scope;
    RegisterVideoEndpoints();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoRegister", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        EXPECT_EQ(Get(endpointHelper, "/api/videos").code, 200);
    });
}

}  // namespace
}  // namespace Endpoints
