#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/live/watch_routes_gate.h"
#include "endpoints/live_endpoint_test_support.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace {

using namespace LiveTest;
using ::testing::HasSubstr;
using ::testing::Not;

const std::string kBroadcast = "00123456789";
const std::string kGoodSession =
    R"({"title":"Evening","description":"All welcome","scheduled_start_at":1800000000000000,)"
    R"("source_url":"https://www.youtube.com/live/00123456789","visibility":"public","permission_ids":[]})";

std::string WithId(int64_t id, std::string body = kGoodSession) {
    return body.insert(1, "\"id\":" + std::to_string(id) + ",");
}

TEST(LiveSessionEndpointTest, OnlyManagersManage) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t id = AddSession(transaction, testDb, "One", "live");
        const std::vector<std::pair<std::string, std::string>> requests = {
            { "/api/live_session_create", kGoodSession },
            { "/api/live_session_update", WithId(id) },
            { "/api/live_session_start", IdBody("id", id) },
            { "/api/live_session_end", IdBody("id", id) },
            { "/api/live_session_cancel", IdBody("id", id) },
            { "/api/live_session_attach_recording", IdBody("id", id, ",\"video_id\":null") } };
        const auto expectAll = [&](int code) {
            EXPECT_EQ(Get(endpointHelper, "/api/manage_live_sessions").code, code);
            for (const auto& [url, body] : requests) {
                EXPECT_EQ(Post(endpointHelper, url, body).code, code) << url;
                EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, url)) << url;
            }
        };
        expectAll(401);
        SignInAsMember(endpointHelper, transaction, "member@example.com");
        expectAll(403);
        EXPECT_EQ(CountRows(transaction, "live_sessions WHERE status = 'live' AND title = 'One'"), 1);
        SignInAsHost(endpointHelper, transaction, "host@example.com");
        for (const auto& [url, body] : requests) {
            EXPECT_EQ(Post(endpointHelper, url, body + "x").code, 400) << url;
            EXPECT_EQ(Post(endpointHelper, url, "[]").code, 400) << url;
        }
    });
}

TEST(LiveSessionEndpointTest, AManagerRunsASessionFromStartToRecording) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsRun", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t host = SignInAsHost(endpointHelper, transaction, "host@example.com").personId;
        const crow::response created = Post(endpointHelper, "/api/live_session_create", kGoodSession);
        ASSERT_EQ(created.code, 200) << created.body;
        const int64_t id = Parse(created)["id"].Get<int64_t>();
        const Json::Value item = Parse(Get(endpointHelper, "/api/manage_live_sessions"))["items"][0];
        EXPECT_EQ(item["title"].Get<std::string>(), "Evening");
        EXPECT_EQ(item["status"].Get<std::string>(), "scheduled");
        EXPECT_THAT(item["source_url"].Get<std::string>(), HasSubstr(kBroadcast));
        EXPECT_TRUE(item["video_id"].IsNull());

        const int64_t video = VideoTest::AddVideo(transaction, testDb, host, "V", "ready", "public");
        const std::string attach = IdBody("id", id, ",\"video_id\":" + std::to_string(video));
        const auto post = [&](const std::string& name, const std::string& body) {
            return Post(endpointHelper, "/api/live_session_" + name, body).code;
        };
        EXPECT_EQ(post("end", IdBody("id", id)), 409);
        EXPECT_EQ(post("start", IdBody("id", id)), 200);
        EXPECT_EQ(post("start", IdBody("id", id)), 200);
        EXPECT_EQ(post("cancel", IdBody("id", id)), 409);
        EXPECT_EQ(post("attach_recording", attach), 409);
        EXPECT_EQ(post("end", IdBody("id", id)), 200);
        EXPECT_EQ(post("end", IdBody("id", id)), 200);
        EXPECT_EQ(post("start", IdBody("id", id)), 409);
        EXPECT_EQ(post("attach_recording", IdBody("id", id, ",\"video_id\":999999999")), 400);
        EXPECT_EQ(post("attach_recording", attach), 200);
        EXPECT_EQ(post("update", WithId(id)), 200);
        EXPECT_EQ(Parse(Get(endpointHelper, "/api/manage_live_sessions"))["items"][0]["video_id"].Get<int64_t>(), video);
        for (const char* name : { "start", "end", "cancel" }) {
            EXPECT_EQ(post(name, IdBody("id", id + 1000)), 404) << name;
        }
        EXPECT_EQ(post("update", WithId(id + 1000)), 404);
        EXPECT_EQ(post("attach_recording", IdBody("id", id + 1000, ",\"video_id\":null")), 404);
        // Wrong shapes, naming the field.
        for (const char* wrong : { R"("title":5)", R"("scheduled_start_at":"soon")", R"("permission_ids":["a"])" }) {
            const crow::response refused =
                Post(endpointHelper, "/api/live_session_create", "{" + std::string(wrong) + "}");
            EXPECT_EQ(refused.code, 400) << wrong;
        }
    });
}

// Which callers get the session, and that the broadcast's ID is in no other answer.
TEST(LiveSessionEndpointTest, TheBroadcastOnlyForWhoeverMayWatch) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsWatch", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const std::string gold = transaction.RunSqlStatementReturningOneValue(
            "INSERT INTO permissions (name, description) VALUES ('live_gold', 'x') RETURNING id");
        std::vector<std::pair<std::string, int64_t>> sessions;
        for (const char* visibility : { "private", "link", "signed_in", "permission", "public" }) {
            sessions.emplace_back(
                visibility, AddSession(transaction, testDb, visibility, "live", visibility));
        }
        transaction.RunSqlStatement("INSERT INTO live_session_permissions (live_session_id, permission_id) "
            "SELECT id, $1::bigint FROM live_sessions WHERE visibility = 'permission'", gold);
        const auto expectMayWatch = [&](const std::string& who, const std::set<std::string>& those) {
            const crow::response list = Get(endpointHelper, "/api/live_sessions");
            EXPECT_EQ(Parse(list)["items"].GetArray().size(), those.size()) << who;
            EXPECT_THAT(list.body, Not(HasSubstr(kBroadcast))) << who;
            for (const auto& [visibility, id] : sessions) {
                const crow::response one =
                    Get(endpointHelper, "/api/live_session/" + std::to_string(id));
                if (those.count(visibility) == 1) {
                    EXPECT_EQ(one.code, 200) << who << ", " << visibility;
                    EXPECT_EQ(Parse(one)["playback"]["youtube_id"].Get<std::string>(), kBroadcast);
                } else {
                    EXPECT_EQ(one.code, 404) << who << ", " << visibility;
                    EXPECT_EQ(one.body, Get(endpointHelper, "/api/live_session/999999999").body);
                }
            }
        };
        expectMayWatch("signed out", { "public" });
        SignInAsMember(endpointHelper, transaction, "member@example.com");
        expectMayWatch("member", { "public", "signed_in" });
        const SignedIn holder = SignInAsMember(endpointHelper, transaction, "holder@example.com");
        endpointHelper.GrantPermissionToPerson(transaction, holder.personId, "live_gold");
        expectMayWatch("holder", { "public", "signed_in", "permission" });
        SignInAsHost(endpointHelper, transaction, "host@example.com");
        expectMayWatch("host", { "public", "signed_in", "permission", "private", "link" });
    });
}

TEST(LiveSessionEndpointTest, PlaysTheBroadcastAndThenTheRecording) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsPlayback", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "owner@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "V", "ready", "public");
        TableHelpers::VideoSources sources(testDb.GetDatabaseHelper());
        sources.SetPrimary(transaction, video, sources.AddSource(transaction, {
            { "video_id", std::to_string(video) }, { "provider", "youtube" },
            { "external_ref", "recording00" } }));
        const int64_t id = AddSession(transaction, testDb, "One", "scheduled");
        const auto get = [&] { return Get(endpointHelper, "/api/live_session/" + std::to_string(id)); };
        // Before, after and called off, the broadcast's address is nobody's business.
        for (const std::string& status : { "scheduled", "ended", "cancelled" }) {
            transaction.RunSqlStatement("UPDATE live_sessions SET status = $1", status);
            EXPECT_EQ(Parse(get())["playback"]["kind"].Get<std::string>(), "none") << status;
            EXPECT_THAT(get().body, Not(HasSubstr(kBroadcast))) << status;
        }
        transaction.RunSqlStatement(
            "UPDATE live_sessions SET status = 'ended', video_id = $1::bigint", std::to_string(video));
        EXPECT_EQ(Parse(get())["recording_video_id"].Get<int64_t>(), video);
        EXPECT_EQ(Parse(get())["playback"]["youtube_id"].Get<std::string>(), "recording00");
        // The recording has its own rule, and may be gone.
        transaction.RunSqlStatement("UPDATE videos SET visibility = 'private'");
        EXPECT_TRUE(Parse(get())["recording_video_id"].IsNull());
        EXPECT_THAT(get().body, Not(HasSubstr("recording00")));
        transaction.RunSqlStatement("DELETE FROM videos");
        EXPECT_EQ(get().code, 200);
        EXPECT_EQ(Parse(get())["playback"]["kind"].Get<std::string>(), "none");
    });
}

}  // namespace

// ---- closed by the app ----

namespace {

class GateThatThrows : public Live::WatchRoutesGate {
public:
    bool IsOpen(Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        throw std::runtime_error("the setting could not be read");
    }
};

// The session here is one its own rule would show to anybody.
TEST(LiveSessionEndpointTest, AnAppCanCloseTheSessionsToEveryone) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsClosed", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t id = AddSession(transaction, testDb, "Open to all", "live", "public");
        const std::string one = "/api/live_session/" + std::to_string(id);

        SetLivePageShown(endpointHelper, true);
        const crow::response listed = Get(endpointHelper, "/api/live_sessions");
        EXPECT_EQ(listed.code, 200);
        EXPECT_THAT(listed.body, HasSubstr("Open to all"));
        const crow::response shown = Get(endpointHelper, one);
        EXPECT_EQ(shown.code, 200);
        EXPECT_THAT(shown.body, HasSubstr(kBroadcast));
        const crow::response missing = Get(endpointHelper, "/api/live_session/999999999");
        ASSERT_EQ(missing.code, 404);

        // Closed, with no restart: the answer a session that doesn't exist gets.
        SetLivePageShown(endpointHelper, false);
        const auto expectClosed = [&](const char* who) {
            for (const std::string& url :
                 { std::string("/api/live_sessions"), one, std::string("/api/live_session/999999999") }) {
                const crow::response response = Get(endpointHelper, url);
                EXPECT_EQ(response.code, 404) << who << " " << url;
                EXPECT_EQ(response.body, missing.body) << who << " " << url;
            }
        };
        expectClosed("signed out");
        SignInAsMember(endpointHelper, transaction, "closed-member@example.com");
        expectClosed("a member");
        SignInAsHost(endpointHelper, transaction, "closed-host@example.com");
        expectClosed("a host");

        // Running the sessions goes on, so a site can schedule before it shows them.
        const crow::response managed = Get(endpointHelper, "/api/manage_live_sessions");
        EXPECT_EQ(managed.code, 200);
        EXPECT_THAT(managed.body, HasSubstr("Open to all"));
        EXPECT_EQ(Post(endpointHelper, "/api/live_session_create", kGoodSession).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/live_session_end", IdBody("id", id)).code, 200);

        SetLivePageShown(endpointHelper, true);
        EXPECT_EQ(Get(endpointHelper, one).code, 200);
    });
}

TEST(LiveSessionEndpointTest, AGateThatFailsShowsNoSession) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSessionsGateFails", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t id = AddSession(transaction, testDb, "Open to all", "live", "public");
        endpointHelper.GetWebApp().SetService<Live::WatchRoutesGate>(
            std::make_shared<GateThatThrows>());
        for (const std::string& url :
             { std::string("/api/live_sessions"), "/api/live_session/" + std::to_string(id) }) {
            const crow::response response = Get(endpointHelper, url);
            EXPECT_EQ(response.code, 500) << url;
            EXPECT_THAT(response.body, Not(HasSubstr("Open to all"))) << url;
        }
    });
}

}  // namespace
