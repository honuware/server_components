#include "endpoints/live_signals.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/create_framework_tables.h"
#include "business_logic/create_live_tables.h"
#include "business_logic/live/guest_view_key.h"
#include "business_logic/live/live_settings.h"
#include "business_logic/live/relay_credentials.h"
#include "endpoints/live_endpoint_test_support.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace {

using namespace LiveTest;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// A session with a host and two guests on stage, all of whom can sign in.
struct Studio {
    EndpointTestHelper endpointHelper;
    int64_t session;
    SignedIn host;
    SignedIn ana;
    SignedIn bo;
    int64_t anaId;
    int64_t boId;

    Studio(Transaction& transaction, TestDatabaseUtil& testDb)
        : endpointHelper(transaction, testDb), session(AddSession(transaction, testDb, "One")),
          host(SignInAsHost(endpointHelper, transaction, "host@example.com")),
          ana(SignInAsMember(endpointHelper, transaction, "ana@example.com")),
          bo(SignInAsMember(endpointHelper, transaction, "bo@example.com")),
          anaId(AddParticipant(transaction, testDb, session, ana.personId, "on_stage")),
          boId(AddParticipant(transaction, testDb, session, bo.personId, "on_stage")) {}

    crow::response SendAsGuest(const std::string& body, const std::string& to = "host") {
        return Post(endpointHelper, "/api/live_signal", IdBody("session_id", session,
            R"(,"as":"guest","kind":"candidate","to":")" + to + R"(","body":")" + body + "\""));
    }
    crow::response SendAsHost(int64_t guest, const std::string& body) {
        return Post(endpointHelper, "/api/live_signal", IdBody("participant_id", guest,
            R"(,"as":"host","kind":"candidate","body":")" + body + "\""));
    }
    crow::response Read(const std::string& as, const std::string& more = "") {
        return Get(endpointHelper, "/api/live_signals?as=" + as + "&session_id="
            + std::to_string(session) + more);
    }
    std::string MakeKey(int64_t guest) {
        SignInAgain(endpointHelper, host);
        const crow::response made =
            Post(endpointHelper, "/api/live_guest_view_key_create", IdBody("participant_id", guest));
        EXPECT_EQ(made.code, 200) << made.body;
        return Parse(made)["key"].Get<std::string>();
    }
};

std::vector<std::string> Bodies(const crow::response& response) {
    if (response.code != 200) {
        return { std::to_string(response.code) };
    }
    std::vector<std::string> bodies;
    const Json::Value answer = Parse(response);
    for (const Json::Value& item : answer["items"].GetArray()) {
        bodies.push_back(item["body"].Get<std::string>());
    }
    return bodies;
}

TEST(LiveSignalEndpointTest, AGuestAndTheHostTalk) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsTalk", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        SignInAgain(studio.endpointHelper, studio.ana);
        const crow::response sent = studio.SendAsGuest("from ana");
        ASSERT_EQ(sent.code, 200) << sent.body;
        const std::string first = std::to_string(Parse(sent)["id"].Get<int64_t>());
        SignInAgain(studio.endpointHelper, studio.bo);
        EXPECT_EQ(studio.SendAsGuest("from bo").code, 200);
        SignInAgain(studio.endpointHelper, studio.host);
        EXPECT_THAT(Bodies(studio.Read("host")), ElementsAre("from ana", "from bo"));
        EXPECT_THAT(Bodies(studio.Read("host", "&after=" + first)), ElementsAre("from bo"));
        const Json::Value item = Parse(studio.Read("host"))["items"][0];
        EXPECT_EQ(item["participant_id"].Get<int64_t>(), studio.anaId);
        EXPECT_EQ(item["from"].Get<std::string>(), "guest");
        EXPECT_EQ(item["kind"].Get<std::string>(), "candidate");
        EXPECT_EQ(studio.SendAsHost(studio.anaId, "to ana").code, 200);
        SignInAgain(studio.endpointHelper, studio.ana);
        EXPECT_THAT(Bodies(studio.Read("guest")), ElementsAre("to ana"));
        SignInAgain(studio.endpointHelper, studio.bo);
        EXPECT_THAT(Bodies(studio.Read("guest")), IsEmpty());
    });
}

TEST(LiveSignalEndpointTest, AGuestCanOnlyBeThemselves) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsOwn", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        SignInAgain(studio.endpointHelper, studio.host);
        studio.SendAsHost(studio.anaId, "for ana only");
        SignInAgain(studio.endpointHelper, studio.bo);
        // Naming ana changes nothing: it goes out, and comes in, as bo.
        EXPECT_THAT(Bodies(studio.Read("guest", "&participant_id=" + std::to_string(studio.anaId))), IsEmpty());
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_signal", IdBody("session_id", studio.session,
            R"(,"as":"guest","to":"host","kind":"offer","body":"x","participant_id":)"
            + std::to_string(studio.anaId) + ",\"person_id\":" + std::to_string(studio.ana.personId))).code, 200);
        EXPECT_EQ(CountRows(transaction, "live_signals WHERE sender = 'guest' AND participant_id = "
            + std::to_string(studio.boId)), 1);
        EXPECT_EQ(CountRows(transaction, "live_signals WHERE sender = 'guest' AND participant_id = "
            + std::to_string(studio.anaId)), 0);
        // Nor can a guest be the host.
        EXPECT_EQ(studio.SendAsHost(studio.anaId, "x").code, 404);
        EXPECT_EQ(studio.Read("host").code, 404);
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_guest_view_key_create",
            IdBody("participant_id", studio.anaId)).code, 403);
    });
}

TEST(LiveSignalEndpointTest, NobodyElseGetsIn) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsNobody", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        const auto expectNothing = [&](const std::string& who) {
            EXPECT_EQ(studio.SendAsGuest("x").code, 404) << who;
            EXPECT_EQ(studio.Read("guest").code, 404) << who;
            EXPECT_EQ(Get(studio.endpointHelper, "/api/live_connection_settings").code, 404) << who;
        };
        SignOut(studio.endpointHelper);
        expectNothing("signed out");
        EXPECT_EQ(studio.Read("host").code, 404);
        EXPECT_EQ(studio.SendAsHost(studio.anaId, "x").code, 404);
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_guest_view_key_create",
            IdBody("participant_id", studio.anaId)).code, 401);
        SignInAsMember(studio.endpointHelper, transaction, "viewer@example.com");
        expectNothing("a viewer");
        // From the moment they are off, whichever way that happened.
        SignInAgain(studio.endpointHelper, studio.host);
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_participant_remove", IdBody("id", studio.anaId)).code, 200);
        EXPECT_EQ(studio.SendAsHost(studio.anaId, "x").code, 404);
        SignInAgain(studio.endpointHelper, studio.ana);
        expectNothing("removed");
        SignInAgain(studio.endpointHelper, studio.bo);
        EXPECT_EQ(studio.SendAsGuest("x").code, 200);
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_stage_leave", IdBody("session_id", studio.session)).code, 200);
        expectNothing("left");
        const int64_t cy = AddParticipant(transaction, testDb, studio.session,
            SignInAsMember(studio.endpointHelper, transaction, "cy@example.com").personId, "invited");
        EXPECT_EQ(studio.SendAsGuest("x").code, 200);
        const SignedIn dee = SignInAsMember(studio.endpointHelper, transaction, "dee@example.com");
        AddParticipant(transaction, testDb, studio.session, dee.personId, "invited");
        SignInAgain(studio.endpointHelper, studio.host);
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_participant_decline", IdBody("id", cy)).code, 200);
        EXPECT_EQ(studio.SendAsHost(cy, "x").code, 404);
        EXPECT_EQ(Post(studio.endpointHelper, "/api/live_session_end", IdBody("id", studio.session)).code, 200);
        EXPECT_EQ(studio.Read("host").code, 404);
        SignInAgain(studio.endpointHelper, dee);
        expectNothing("ended");
    });
}

TEST(LiveSignalEndpointTest, WrongRequestsNameTheField) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsWrong", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        SignInAgain(studio.endpointHelper, studio.ana);
        const std::string session = std::to_string(studio.session);
        const std::vector<std::pair<std::string, std::string>> bodies = {
            { "{}", "as" }, { R"({"as":"view"})", "as" }, { R"({"as":"guest"})", "session_id" },
            { R"({"as":"guest","to":"guest","kind":"offer","session_id":)" + session + "}", "to" },
            { R"({"as":"guest","to":"host","kind":"hi","session_id":)" + session + "}", "kind" },
            { R"({"as":"guest","to":"host","kind":"offer","body":5,"session_id":)" + session + "}", "body" } };
        for (const auto& [body, field] : bodies) {
            const crow::response refused = Post(studio.endpointHelper, "/api/live_signal", body);
            EXPECT_EQ(refused.code, 400) << body;
            EXPECT_THAT(refused.body, HasSubstr(field)) << body;
        }
        EXPECT_EQ(studio.Read("view").code, 400);
        EXPECT_EQ(studio.Read("guest", "&after=soon").code, 400);
        EXPECT_EQ(studio.Read("guest", "&after=-1").code, 400);
        EXPECT_EQ(Get(studio.endpointHelper, "/api/live_signals?as=guest").code, 400);
        EXPECT_FALSE(PassesCsrfGuardWithoutToken(studio.endpointHelper, "/api/live_signal"));
        // Past the limit.
        transaction.RunSqlStatement("UPDATE live_participants SET signal_count = 300, "
            "signal_minute_at = now_us()");
        EXPECT_EQ(studio.SendAsGuest("x").code, 429);
    });
}

TEST(LiveSignalEndpointTest, AKeyShowsItsOneGuestAndNothingMore) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsKey", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        EndpointTestHelper& app = studio.endpointHelper;
        const std::string key = studio.MakeKey(studio.anaId);
        SignInAgain(app, studio.ana);
        studio.SendAsGuest("ana to view", "view");
        studio.SendAsGuest("ana to host");
        SignInAgain(app, studio.bo);
        studio.SendAsGuest("bo to view", "view");
        SignOut(app);
        EXPECT_THAT(Bodies(Get(app, "/api/live_view_signals", key)), ElementsAre("ana to view"));
        // Whatever the page adds, it's the key's guest.
        const std::string extra = "\"participant_id\":" + std::to_string(studio.boId);
        EXPECT_EQ(Post(app, "/api/live_view_signal",
            "{\"kind\":\"answer\",\"body\":\"view to ana\"," + extra + "}", key).code, 200);
        EXPECT_THAT(Bodies(Get(app, "/api/live_view_signals?participant_id=" + std::to_string(studio.boId), key)),
            ElementsAre("ana to view"));
        EXPECT_EQ(Get(app, "/api/live_view_signals?after=x", key).code, 400);
        EXPECT_EQ(Get(app, "/api/live_view_connection_settings", key).code, 200);
        // It opens none of the signed-in routes, and none without it.
        EXPECT_EQ(Get(app, "/api/live_connection_settings", key).code, 404);
        EXPECT_EQ(Get(app, "/api/live_signals?as=host&session_id=" + std::to_string(studio.session), key).code, 404);
        EXPECT_EQ(Get(app, "/api/live_participants/" + std::to_string(studio.session), key).code, 401);
        EXPECT_EQ(Get(app, "/api/live_view_signals").code, 404);
        EXPECT_EQ(Get(app, "/api/live_view_signals?key=" + key).code, 404);
        EXPECT_TRUE(PassesCsrfGuardWithoutToken(app, "/api/live_view_signal"));
        SignInAgain(app, studio.ana);
        EXPECT_THAT(Bodies(studio.Read("guest")), ElementsAre("view to ana"));
        SignInAgain(app, studio.bo);
        EXPECT_THAT(Bodies(studio.Read("guest")), IsEmpty());
    });
}

TEST(LiveSignalEndpointTest, AKeyStopsWithItsGuestAndWithTheSession) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsKeyStops", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        EndpointTestHelper& app = studio.endpointHelper;
        const std::string anaKey = studio.MakeKey(studio.anaId);
        const std::string boKey = studio.MakeKey(studio.boId);
        const auto expectStopped = [&](const std::string& key) {
            EXPECT_EQ(Get(app, "/api/live_view_signals", key).code, 404);
            EXPECT_EQ(Get(app, "/api/live_view_connection_settings", key).code, 404);
            EXPECT_EQ(Post(app, "/api/live_view_signal", R"({"kind":"offer","body":"x"})", key).code, 404);
        };
        Post(app, "/api/live_participant_send_back", IdBody("id", studio.anaId));
        expectStopped(anaKey);
        EXPECT_EQ(Post(app, "/api/live_guest_view_key_create", IdBody("participant_id", studio.anaId)).code, 404);
        EXPECT_EQ(Get(app, "/api/live_view_signals", boKey).code, 200);
        Post(app, "/api/live_session_end", IdBody("id", studio.session));
        expectStopped(boKey);
        // A page that goes on asking with a key that has stopped isn't guessing.
        EXPECT_EQ(CountRows(transaction, "login_attempts WHERE kind = 'live_guest_view_key'"), 0);
    });
}

TEST(LiveSignalEndpointTest, MadeUpKeysAreCountedByAddress) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsGuess", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        const std::string url = "/api/live_view_signals";
        for (int i = 0; i < Live::GuestViewKeys::kMaxUnknownPerIp; ++i) {
            ASSERT_EQ(Get(studio.endpointHelper, url, "guess" + std::to_string(i), "203.0.113.9").code, 404) << i;
        }
        EXPECT_EQ(Get(studio.endpointHelper, url, "guess", "203.0.113.9").code, 429);
        EXPECT_EQ(Get(studio.endpointHelper, url, "guess", "203.0.113.10").code, 404);
        // The real page at that address goes on working.
        const std::string key = studio.MakeKey(studio.anaId);
        EXPECT_EQ(Get(studio.endpointHelper, url, key, "203.0.113.9").code, 200);
    });
}

// The relay's shared secret and a guest-view key's hash are in no answer and no log
// line, and the key only in the answer that makes it.
TEST(LiveSignalEndpointTest, SecretsStayOnTheServer) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsSecrets", [&](Transaction& transaction) {
        Studio studio(transaction, testDb);
        EndpointTestHelper& app = studio.endpointHelper;
        const std::string secret = "relay-shared-secret-for-this-test";
        app.GetSecretsHelper()->AddSecretTest(Live::kRelayUrlSetting, "turn:turn.example.com:3478");
        app.GetSecretsHelper()->AddSecretTest(Live::kRelaySharedSecretSetting, secret);
        std::string answers;
        std::string logged;
        std::string key;
        std::vector<Json::Value> relays;
        {
            LogCapture log;
            key = studio.MakeKey(studio.anaId);
            const auto keep = [&](const crow::response& response) {
                answers += response.body + "\n";
                return response.code;
            };
            const auto keepRelay = [&](const crow::response& response) {
                keep(response);
                relays.push_back(Parse(response)["ice_servers"][1]);
            };
            const std::string session = std::to_string(studio.session);
            keepRelay(Get(app, "/api/live_connection_settings"));
            SignInAgain(app, studio.ana);
            keepRelay(Get(app, "/api/live_connection_settings"));
            keepRelay(Get(app, "/api/live_view_connection_settings", key));
            keep(Get(app, "/api/live_participation/" + session));
            SignInAgain(app, studio.host);
            for (const std::string& url : { std::string("/api/manage_live_sessions"),
                     "/api/live_participants/" + session, "/api/live_session/" + session,
                     "/api/live_signals?as=host&session_id=" + session }) {
                EXPECT_EQ(keep(Get(app, url)), 200) << url;
            }
            keep(Get(app, "/api/live_view_signals", key));
            keep(Get(app, "/api/live_view_signals", key + "x"));
            // Broken on purpose: an error must not quote what was sent.
            keep(Post(app, "/api/live_view_signal", "{", key));
            logged = log.str();
        }
        ASSERT_EQ(relays.size(), 3u);
        const std::vector<std::string> names = {
            ":host", ":guest-" + std::to_string(studio.anaId), ":view-" + std::to_string(studio.anaId) };
        for (size_t i = 0; i < relays.size(); ++i) {
            const std::string username = relays[i]["username"].Get<std::string>();
            EXPECT_THAT(username, ::testing::EndsWith(names[i]));
            EXPECT_EQ(relays[i]["credential"].Get<std::string>(), Live::HmacSha1Base64(secret, username));
            EXPECT_EQ(relays[i]["urls"][0].Get<std::string>(), "turn:turn.example.com:3478");
        }
        const std::string hash =
            transaction.RunSqlStatementReturningOneValue("SELECT key_hash FROM live_guest_view_keys");
        ASSERT_FALSE(hash.empty());
        for (const std::string& hidden : { secret, key, hash }) {
            EXPECT_THAT(answers, Not(HasSubstr(hidden)));
            EXPECT_THAT(logged, Not(HasSubstr(hidden)));
        }
    });
}

// The settings, and with them the secret, are in no table the admin pages open.
TEST(LiveSignalEndpointTest, TheRelaySecretIsInNoAdminTable) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveSignalsAdmin", [&](Transaction& transaction) {
        DbSchema::DatabaseInfo info("live_secret_admin_test");
        PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);
        PopulateLiveAdminMetadata(transaction);
        ASSERT_GT(CountRows(transaction, "admin_top_level_tables"), 0);
        for (const char* list : { "admin_top_level_tables", "admin_nested_tables", "allowed_tables" }) {
            EXPECT_EQ(CountRows(transaction, std::string(list)
                + " WHERE name = 'config_secrets' OR name LIKE 'live%'"), 0) << list;
        }
    });
}

}  // namespace
