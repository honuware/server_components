#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/live/live_settings.h"
#include "endpoints/live_endpoint_test_support.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace {

using namespace LiveTest;
using ::testing::HasSubstr;
using ::testing::Not;

const std::vector<std::string> kHostRoutes = { "/api/live_participant_invite",
    "/api/live_participant_decline", "/api/live_participant_send_back", "/api/live_participant_remove" };
const std::vector<std::string> kOwnRoutes = { "/api/live_join_request", "/api/live_join_cancel",
    "/api/live_stage_enter", "/api/live_stage_leave" };

Json::Value Participation(EndpointTestHelper& endpointHelper, int64_t session) {
    return Parse(Get(endpointHelper, "/api/live_participation/" + std::to_string(session)));
}

// What the page sends when every box is ticked, with the wording's current version.
std::string AskBody(EndpointTestHelper& endpointHelper, int64_t session) {
    return IdBody("session_id", session,
        R"(,"agrees_to_recording":true,"agrees_to_being_shown":true,"confirms_adult":true,"consent_version":")"
        + Participation(endpointHelper, session)["consent"]["version"].Get<std::string>() + "\"");
}

TEST(ParticipationEndpointTest, WhoMayUseWhich) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t guest = AddParticipant(transaction, testDb, session,
            AddPerson(transaction, testDb, "ana@example.com"), "invited");
        const std::string list = "/api/live_participants/" + std::to_string(session);
        const auto expectHostRoutes = [&](int code) {
            EXPECT_EQ(Get(endpointHelper, list).code, code);
            for (const std::string& url : kHostRoutes) {
                EXPECT_EQ(Post(endpointHelper, url, IdBody("id", guest)).code, code) << url;
            }
        };
        expectHostRoutes(401);
        EXPECT_EQ(Get(endpointHelper, "/api/live_participation/" + std::to_string(session)).code, 401);
        for (const std::string& url : kOwnRoutes) {
            EXPECT_EQ(Post(endpointHelper, url, IdBody("session_id", session)).code, 401) << url;
            EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, url)) << url;
        }
        SignInAsMember(endpointHelper, transaction, "member@example.com");
        expectHostRoutes(403);
        EXPECT_EQ(StatusOf(transaction, guest), "invited");
        SignInAsHost(endpointHelper, transaction, "host@example.com");
        EXPECT_EQ(Get(endpointHelper, list).code, 200);
        EXPECT_EQ(Get(endpointHelper, "/api/live_participants/999999999").code, 404);
        for (const std::string& url : kHostRoutes) {
            EXPECT_EQ(Post(endpointHelper, url, IdBody("id", 999999999)).code, 404) << url;
            EXPECT_EQ(Post(endpointHelper, url, "{}").code, 400) << url;
        }
    });
}

TEST(ParticipationEndpointTest, FromAskingToLeaving) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationWhole", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t session = AddSession(transaction, testDb, "One");
        const SignedIn host = SignInAsHost(endpointHelper, transaction, "host@example.com");
        const SignedIn ana = SignInAsMember(endpointHelper, transaction, "ana@example.com");
        AddParticipant(transaction, testDb, session,
            AddPerson(transaction, testDb, "bo@example.com"), "on_stage");
        Json::Value own = Participation(endpointHelper, session);
        EXPECT_TRUE(own["participation"].IsNull());
        EXPECT_EQ(own["consent"]["text"].Get<std::string>(), Live::kDefaultConsentText);
        EXPECT_TRUE(own["consent"]["asks_to_confirm_adult"].Get<bool>());

        const crow::response asked =
            Post(endpointHelper, "/api/live_join_request", AskBody(endpointHelper, session));
        ASSERT_EQ(asked.code, 200) << asked.body;
        const int64_t id = Parse(asked)["id"].Get<int64_t>();
        EXPECT_EQ(Post(endpointHelper, "/api/live_join_request", AskBody(endpointHelper, session)).code, 409);
        EXPECT_EQ(Post(endpointHelper, "/api/live_stage_enter", IdBody("session_id", session)).code, 409);
        own = Participation(endpointHelper, session);
        EXPECT_EQ(own["participation"]["status"].Get<std::string>(), "requested");
        // Not on stage yet: no names.
        EXPECT_EQ(own["others_on_stage"].GetArray().size(), 0u);

        SignInAgain(endpointHelper, host);
        const Json::Value list =
            Parse(Get(endpointHelper, "/api/live_participants/" + std::to_string(session)));
        EXPECT_EQ(list["stage_limit"].Get<int64_t>(), 2);
        ASSERT_EQ(list["items"].GetArray().size(), 2u);
        bool listed = false;
        for (const Json::Value& item : list["items"].GetArray()) {
            if (item["id"].Get<int64_t>() == id) {
                listed = true;
                EXPECT_THAT(item["name"].Get<std::string>(), HasSubstr("ana"));
                EXPECT_TRUE(item["agreed_to_recording"].Get<bool>());
                EXPECT_FALSE(item["consented_at"].IsNull());
            }
        }
        EXPECT_TRUE(listed);
        const crow::response invited = Post(endpointHelper, "/api/live_participant_invite", IdBody("id", id));
        ASSERT_EQ(invited.code, 200) << invited.body;
        EXPECT_EQ(Parse(invited)["status"].Get<std::string>(), "invited");

        SignInAgain(endpointHelper, ana);
        EXPECT_EQ(Post(endpointHelper, "/api/live_stage_enter", IdBody("session_id", session)).code, 200);
        own = Participation(endpointHelper, session);
        EXPECT_EQ(own["participation"]["status"].Get<std::string>(), "on_stage");
        EXPECT_EQ(own["others_on_stage"][0].Get<std::string>(), "bo Guest");
        const crow::response left =
            Post(endpointHelper, "/api/live_stage_leave", IdBody("session_id", session));
        EXPECT_EQ(Parse(left)["status"].Get<std::string>(), "left");
        EXPECT_EQ(Post(endpointHelper, "/api/live_stage_leave", IdBody("session_id", session)).code, 200);
        EXPECT_EQ(Participation(endpointHelper, session)["others_on_stage"].GetArray().size(), 0u);

        SignInAgain(endpointHelper, host);
        EXPECT_EQ(Post(endpointHelper, "/api/live_participant_invite", IdBody("id", id)).code, 409);
    });
}

TEST(ParticipationEndpointTest, NoRequestWithoutConsent) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationNoConsent", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t session = AddSession(transaction, testDb, "One");
        SignInAsMember(endpointHelper, transaction, "ana@example.com");
        const std::string good = AskBody(endpointHelper, session);
        const auto without = [&](const std::string& from, const std::string& to) {
            std::string body = good;
            body.replace(body.find(from), from.size(), to);
            return Post(endpointHelper, "/api/live_join_request", body);
        };
        for (const std::string& box : { "agrees_to_recording", "agrees_to_being_shown", "confirms_adult" }) {
            for (const std::string& answer : { "false", "null", "\"true\"", "1" }) {
                const crow::response refused = without("\"" + box + "\":true", "\"" + box + "\":" + answer);
                EXPECT_EQ(refused.code, 400) << box << " " << answer;
                EXPECT_THAT(refused.body, HasSubstr(box));
            }
        }
        EXPECT_EQ(without("consent_version", "other_field").code, 400);
        // No other route makes a request either, in any order.
        for (const char* url : { "/api/live_stage_enter", "/api/live_join_cancel", "/api/live_stage_leave" }) {
            EXPECT_EQ(Post(endpointHelper, url, good).code, 404) << url;
        }
        EXPECT_EQ(CountRows(transaction, "live_participants"), 0);
        // The site's own wording is what they get and agree to.
        endpointHelper.GetSecretsHelper()->AddSecretTest(Live::kConsentTextSetting, "Our own words.");
        EXPECT_EQ(Post(endpointHelper, "/api/live_join_request", good).code, 400);
        EXPECT_EQ(Participation(endpointHelper, session)["consent"]["text"].Get<std::string>(), "Our own words.");
        EXPECT_EQ(Post(endpointHelper, "/api/live_join_request", AskBody(endpointHelper, session)).code, 200);
    });
}

TEST(ParticipationEndpointTest, AMemberOnlyEverTouchesTheirOwn) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationOwn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t session = AddSession(transaction, testDb, "One");
        const int64_t anaPerson = AddPerson(transaction, testDb, "ana@example.com");
        const int64_t anaId = AddParticipant(transaction, testDb, session, anaPerson, "invited");
        SignInAsMember(endpointHelper, transaction, "bo@example.com");
        const Json::Value own = Participation(endpointHelper, session);
        EXPECT_TRUE(own["participation"].IsNull());
        // Whatever else the body names, it's the caller's own row that is looked for.
        const std::string body = IdBody("session_id", session, ",\"id\":" + std::to_string(anaId)
            + ",\"participant_id\":" + std::to_string(anaId) + ",\"person_id\":" + std::to_string(anaPerson));
        for (const char* url : { "/api/live_stage_enter", "/api/live_join_cancel", "/api/live_stage_leave" }) {
            const crow::response refused = Post(endpointHelper, url, body);
            EXPECT_EQ(refused.code, 404) << url;
            EXPECT_THAT(refused.body, Not(HasSubstr("ana")));
        }
        EXPECT_EQ(StatusOf(transaction, anaId), "invited");
    });
}

TEST(ParticipationEndpointTest, ASessionTheyMayNotWatchIsNotThere) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationHidden", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t open = AddSession(transaction, testDb, "Open");
        const int64_t hidden = AddSession(transaction, testDb, "Hidden", "live", "private");
        const SignedIn ana = SignInAsMember(endpointHelper, transaction, "ana@example.com");
        std::string body = AskBody(endpointHelper, open);
        body.replace(body.find(std::to_string(open)), std::to_string(open).size(), std::to_string(hidden));
        EXPECT_EQ(Post(endpointHelper, "/api/live_join_request", body).code, 404);
        EXPECT_EQ(Get(endpointHelper, "/api/live_participation/" + std::to_string(hidden)).code, 404);
        // Somebody let in before it was hidden can't come on, but can see it and go.
        const int64_t id = AddParticipant(transaction, testDb, hidden, ana.personId, "invited");
        EXPECT_EQ(Post(endpointHelper, "/api/live_stage_enter", IdBody("session_id", hidden)).code, 404);
        EXPECT_EQ(Get(endpointHelper, "/api/live_participation/" + std::to_string(hidden)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/live_join_cancel", IdBody("session_id", hidden)).code, 200);
        EXPECT_EQ(StatusOf(transaction, id), "left");
    });
}

}  // namespace

// ---- closed by the app ----

namespace {

// With the site's sessions closed nobody asks to join or comes on stage, whatever
// they send, and nobody is kept on camera either.
TEST(ParticipationEndpointTest, AClosedSiteTakesNoGuestsAndLetsThemLeave) {
    ServerConfigScope serverConfig;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationClosed", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t session = AddSession(transaction, testDb, "One");
        const std::string own = "/api/live_participation/" + std::to_string(session);
        const std::string inSession = IdBody("session_id", session);
        SetLivePageShown(endpointHelper, true);
        const SignedIn host = SignInAsHost(endpointHelper, transaction, "host@example.com");
        const SignedIn bo = SignInAsMember(endpointHelper, transaction, "bo@example.com");
        const int64_t boRequest = AddParticipant(transaction, testDb, session, bo.personId, "on_stage");
        const SignedIn cy = SignInAsMember(endpointHelper, transaction, "cy@example.com");
        const int64_t cyRequest = AddParticipant(transaction, testDb, session, cy.personId, "invited");
        const int64_t deeRequest = AddParticipant(transaction, testDb, session,
            AddPerson(transaction, testDb, "dee@example.com"), "requested");
        const SignedIn ana = SignInAsMember(endpointHelper, transaction, "ana@example.com");
        const std::string ask = AskBody(endpointHelper, session);
        const crow::response missing = Get(endpointHelper, "/api/live_participation/999999999");
        ASSERT_EQ(missing.code, 404);

        SetLivePageShown(endpointHelper, false);
        const auto expectClosed = [&](const char* who) {
            const auto expectNotThere = [&](const crow::response& response, const std::string& what) {
                EXPECT_EQ(response.code, 404) << who << " " << what;
                EXPECT_EQ(response.body, missing.body) << who << " " << what;
            };
            expectNotThere(Get(endpointHelper, own), own);
            for (const std::string& url : { "/api/live_join_request", "/api/live_stage_enter" }) {
                for (const std::string& body : { ask, inSession, std::string("not json") }) {
                    expectNotThere(Post(endpointHelper, url, body), url + " " + body);
                }
            }
        };
        expectClosed("somebody who never asked");
        EXPECT_EQ(CountRows(transaction, "live_participants"), 3);
        SignInAgain(endpointHelper, cy);
        expectClosed("an invited guest");
        EXPECT_EQ(StatusOf(transaction, cyRequest), "invited");
        SignOut(endpointHelper);
        expectClosed("signed out");

        // Getting off camera, and turning an invitation down, never ask the gate.
        SignInAgain(endpointHelper, bo);
        expectClosed("a guest on stage");
        const crow::response left = Post(endpointHelper, "/api/live_stage_leave", inSession);
        EXPECT_EQ(left.code, 200) << left.body;
        EXPECT_EQ(StatusOf(transaction, boRequest), "left");
        SignInAgain(endpointHelper, cy);
        EXPECT_EQ(Post(endpointHelper, "/api/live_join_cancel", inSession).code, 200);
        EXPECT_NE(StatusOf(transaction, cyRequest), "invited");

        // The host still sees who is there and can act on them.
        SignInAgain(endpointHelper, host);
        expectClosed("the host");
        EXPECT_EQ(Get(endpointHelper, "/api/live_participants/" + std::to_string(session)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/live_participant_decline", IdBody("id", deeRequest)).code, 200);
        EXPECT_EQ(StatusOf(transaction, deeRequest), "declined");

        SetLivePageShown(endpointHelper, true);
        SignInAgain(endpointHelper, ana);
        const crow::response asked = Post(endpointHelper, "/api/live_join_request", ask);
        EXPECT_EQ(asked.code, 200) << asked.body;
    });
}

}  // namespace
