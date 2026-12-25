#include "endpoints/video_transcripts.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/effective_permissions_provider.h"
#include "business_logic/video/video_library_settings.h"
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

constexpr const char* kSave = "/api/video_transcript_save";
constexpr const char* kTotals = "/api/video_search_totals";

std::string TranscriptUrl(int64_t videoId) {
    return "/api/video_transcript?video_id=" + std::to_string(videoId);
}

std::string SearchUrl(const std::string& encoded) {
    return "/api/video_transcript_search?q=" + encoded;
}

std::string SaveBody(int64_t videoId, const std::string& lines) {
    return R"({"video_id":)" + std::to_string(videoId) + R"(,"language":"en","lines":)" + lines + "}";
}

std::string OneLine(int64_t videoId, const std::string& words) {
    return SaveBody(videoId, R"([{"start_ms":1000,"end_ms":2000,"text":")" + words + R"("}])");
}

// A file of endpoints/example_files, which other repositories test against.
Json::Value Example(const std::string& name) {
    std::ifstream stream(
        std::filesystem::path(__FILE__).parent_path() / "example_files" / name,
        std::ios::in | std::ios::binary);
    EXPECT_TRUE(stream.is_open()) << name;
    std::ostringstream text;
    text << stream.rdbuf();
    return Json::Value::FromText(text.str());
}

std::vector<std::string> TitlesFound(const crow::response& response) {
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> titles;
    const Json::Value body = Parse(response);  // the loop's array is a part of it
    for (const Json::Value& item : body["items"].GetArray()) {
        titles.push_back(item["video"]["title"].Get<std::string>());
    }
    std::sort(titles.begin(), titles.end());
    return titles;
}

// ---- The example files ----

TEST(VideoTranscriptEndpointTest, TheExampleFilesAreWhatTheRoutesTakeAndAnswer) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptExamples", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "example-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Handstand basics");
        // An answer for the real video, as the example's own.
        const auto answer = [&](const std::string& url) {
            const crow::response response = Get(endpointHelper, url);
            EXPECT_EQ(response.code, 200) << response.body;
            Json::Value body = Parse(response);
            if (body.HasChild("video_id")) {
                EXPECT_EQ(body["video_id"].Get<int64_t>(), video);
                body["video_id"] = 7;
            }
            return body;
        };
        EXPECT_EQ(answer(TranscriptUrl(video)), Example("video_transcript_none_answer.json"));
        Json::Value none = answer(SearchUrl("hollow%20body"));
        EXPECT_EQ(none, Example("video_transcript_search_none_answer.json"));

        Json::Value request = Example("video_transcript_save_request.json");
        request["video_id"] = video;
        const crow::response saved = Post(endpointHelper, kSave, request.ToString());
        ASSERT_EQ(saved.code, 200) << saved.body;
        EXPECT_EQ(saved.body, R"({"id":)" + std::to_string(video) + "}");
        EXPECT_EQ(answer(TranscriptUrl(video)), Example("video_transcript_answer.json"));

        SignOut(endpointHelper);
        Json::Value found = answer(SearchUrl("hollow%20body"));
        const Json::Value example = Example("video_transcript_search_answer.json");
        ASSERT_EQ(found["items"].GetArray().size(), example["items"].GetArray().size());
        for (size_t i = 0; i < found["items"].GetArray().size(); ++i) {
            Json::Value& shown = found["items"][i]["video"];
            EXPECT_EQ(shown["id"].Get<int64_t>(), video);
            shown["id"] = 7;
            // The test's video was never put on the site by a save.
            shown["added_at"] = example["items"][i]["video"]["added_at"];
        }
        EXPECT_EQ(found, example) << found.ToString();

        transaction.RunSqlStatement("DELETE FROM video_search_totals");
        SignInAsManager(endpointHelper, transaction, "example-second@example.com");
        for (int i = 0; i < 5; ++i) {
            Get(endpointHelper, SearchUrl("Sore%20Wrists"));
        }
        Get(endpointHelper, SearchUrl("splits"));
        Json::Value totals = answer(kTotals);
        const Json::Value exampleTotals = Example("video_search_totals_answer.json");
        ASSERT_EQ(totals["items"].GetArray().size(), 2u);
        for (size_t i = 0; i < 2; ++i) {
            EXPECT_EQ(totals["items"][i]["last_day"].Get<std::string>().size(), 10u);
            totals["items"][i]["last_day"] = exampleTotals["items"][i]["last_day"];
        }
        EXPECT_EQ(totals, exampleTotals) << totals.ToString();

        Json::Value clear = Example("video_transcript_clear_request.json");
        clear["video_id"] = video;
        ASSERT_EQ(Post(endpointHelper, kSave, clear.ToString()).code, 200);
        EXPECT_EQ(answer(TranscriptUrl(video)), Example("video_transcript_none_answer.json"));
    });
}

// ---- POST /api/video_transcript_save ----

TEST(VideoTranscriptEndpointTest, WhatIsWrongAnswers400And404AndKeepsWhatWasThere) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptBad", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsAdmin(endpointHelper, transaction, testDb, "bad-admin@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Class");
        const std::string id = std::to_string(video);
        ASSERT_EQ(Post(endpointHelper, kSave, OneLine(video, "Kept")).code, 200);
        for (const std::string& bad : std::vector<std::string>{
                 "", "[]", "{}", R"({"video_id":)" + id + "}", SaveBody(video, "null"),
                 SaveBody(video, R"(["x"])"), SaveBody(video, R"([{"end_ms":1,"text":"A"}])"),
                 SaveBody(video, R"([{"start_ms":0,"text":"A"}])"),
                 SaveBody(video, R"([{"start_ms":"0","end_ms":1,"text":"A"}])"),
                 SaveBody(video, R"([{"start_ms":0,"end_ms":1.5,"text":"A"}])"),
                 SaveBody(video, R"([{"start_ms":0,"end_ms":1}])"),
                 SaveBody(video, R"([{"start_ms":0,"end_ms":1,"text":5}])"),
                 SaveBody(video, R"([{"start_ms":2,"end_ms":1,"text":"A"}])"),
                 R"({"video_id":)" + id + R"(,"lines":[{"start_ms":0,"end_ms":1,"text":"A"}]})",
                 R"({"video_id":)" + id + R"(,"language":3,"lines":[]})" }) {
            EXPECT_EQ(Post(endpointHelper, kSave, bad).code, 400) << bad;
        }
        EXPECT_EQ(Post(endpointHelper, kSave, SaveBody(video + 1000, "[]")).code, 404);
        EXPECT_THAT(Get(endpointHelper, TranscriptUrl(video)).body, HasSubstr("Kept"));
    });
}

TEST(VideoTranscriptEndpointTest, OnlyWhoMayEditTheVideoSavesItsTranscript) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "transcript-owner@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, owner, "Taught");
        const int64_t other = AddPlayableVideo(transaction, testDb, owner, "Another's");
        const std::string body = OneLine(video, "Mine");
        EXPECT_EQ(Post(endpointHelper, kSave, body).code, 401);
        EXPECT_EQ(Get(endpointHelper, kTotals).code, 401);

        const int64_t instructor = endpointHelper.SignInAsNewPerson(transaction, "teaches@example.com");
        EXPECT_EQ(Post(endpointHelper, kSave, body).code, 403);
        // The same for a video there isn't, so nobody learns which there are.
        EXPECT_EQ(Post(endpointHelper, kSave, OneLine(other + 1000, "None")).code, 403);
        FileVideo(transaction, testDb, video, { instructor }, 0, {});
        EXPECT_EQ(Post(endpointHelper, kSave, body).code, 200);
        EXPECT_EQ(Post(endpointHelper, kSave, OneLine(other, "Not mine")).code, 403);
        // What people searched for is for whoever manages every video.
        EXPECT_EQ(Get(endpointHelper, kTotals).code, 403);
        EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, crow::HTTPMethod::Post, kSave));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT string_agg(words, ',') FROM video_transcript_lines"), "Mine");
    });
}

// ---- Who gets the words ----

// Every way a video can be closed to somebody: neither route says a word of it.
TEST(VideoTranscriptEndpointTest, NobodyGetsTheWordsOfAVideoTheyMayNotWatch) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptHidden", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "hides@example.com");
        std::vector<int64_t> hidden;
        for (const auto& [visibility, status] : std::vector<std::pair<std::string, std::string>>{
                 { "private", "ready" }, { "link", "ready" }, { "permission", "ready" },
                 { "public", "draft" }, { "public", "archived" } }) {
            hidden.push_back(AddPlayableVideo(
                transaction, testDb, manager, visibility + status, visibility, status));
            ASSERT_EQ(Post(endpointHelper, kSave, OneLine(hidden.back(), "Whispered")).code, 200);
            // Someone who may watch it does get them.
            EXPECT_THAT(Get(endpointHelper, TranscriptUrl(hidden.back())).body, HasSubstr("Whispered"));
        }
        const auto expectNothing = [&] {
            const std::string missing = Get(endpointHelper, TranscriptUrl(hidden.back() + 1000)).body;
            for (int64_t video : hidden) {
                const crow::response response = Get(endpointHelper, TranscriptUrl(video));
                EXPECT_EQ(response.code, 404);
                EXPECT_EQ(response.body, missing);
            }
            EXPECT_EQ(Get(endpointHelper, SearchUrl("whispered")).body, R"({"items":[],"total":0})");
        };
        endpointHelper.SignInAsNewPerson(transaction, "hidden-from@example.com");
        expectNothing();
        SignOut(endpointHelper);
        expectNothing();
    });
}

// An app's passes: holding one opens the video until it runs out.
class PassUntilItExpires : public Video::EffectivePermissionsProvider {
public:
    PassUntilItExpires(int64_t permissionId, std::shared_ptr<bool> expired)
        : permissionId_(permissionId), expired_(std::move(expired)) {}
    std::vector<int64_t> GetEffectivePermissionIds(
        Transaction&, DatabaseHelper, int64_t) const override {
        return *expired_ ? std::vector<int64_t>() : std::vector<int64_t>{ permissionId_ };
    }

private:
    int64_t permissionId_;
    std::shared_ptr<bool> expired_;
};

TEST(VideoTranscriptEndpointTest, APassOpensTheWordsUntilItExpires) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptPass", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "pass-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "For the pass", "permission");
        const int64_t pass = AddPermission(transaction, testDb, "video_pass");
        LimitToPermission(transaction, testDb, video, pass);
        ASSERT_EQ(Post(endpointHelper, kSave, OneLine(video, "Paid words")).code, 200);

        const auto expired = std::make_shared<bool>(false);
        endpointHelper.GetWebApp().SetService<Video::EffectivePermissionsProvider>(
            std::make_shared<PassUntilItExpires>(pass, expired));
        endpointHelper.SignInAsNewPerson(transaction, "pass-holder@example.com");
        EXPECT_THAT(Get(endpointHelper, TranscriptUrl(video)).body, HasSubstr("Paid words"));
        EXPECT_THAT(TitlesFound(Get(endpointHelper, SearchUrl("paid"))), ElementsAre("For the pass"));

        *expired = true;
        EXPECT_EQ(Get(endpointHelper, TranscriptUrl(video)).code, 404);
        EXPECT_THAT(Get(endpointHelper, SearchUrl("paid")).body, Not(HasSubstr("words")));
        SignOut(endpointHelper);
        *expired = false;  // a visitor holds nothing, whatever the app's passes say
        EXPECT_EQ(Get(endpointHelper, TranscriptUrl(video)).code, 404);
        EXPECT_THAT(TitlesFound(Get(endpointHelper, SearchUrl("paid"))), IsEmpty());
    });
}

TEST(VideoTranscriptEndpointTest, AVideoIdIsNeeded) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TranscriptNoId", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        for (const char* url : { "/api/video_transcript", "/api/video_transcript?video_id=",
                 "/api/video_transcript?video_id=0", "/api/video_transcript?video_id=-1",
                 "/api/video_transcript?video_id=x" }) {
            EXPECT_EQ(Get(endpointHelper, url).code, 400) << url;
        }
    });
}

// ---- GET /api/video_transcript_search ----

TEST(VideoTranscriptSearchTest, AVisitorAndAMemberEachFindWhatTheyMayWatch) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchRoute", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "search-manager@example.com");
        for (const auto& [title, visibility] : std::vector<std::pair<std::string, std::string>>{
                 { "Open", "public" }, { "Members", "signed_in" }, { "Hidden", "private" } }) {
            const int64_t video = AddPlayableVideo(transaction, testDb, manager, title, visibility);
            ASSERT_EQ(Post(endpointHelper, kSave, OneLine(video, "Wrist stretch")).code, 200);
        }
        const std::string search = SearchUrl("wrists");
        EXPECT_THAT(TitlesFound(Get(endpointHelper, search)), ElementsAre("Hidden", "Members", "Open"));
        endpointHelper.SignInAsNewPerson(transaction, "search-route-member@example.com");
        const crow::response theirs = Get(endpointHelper, search);
        EXPECT_THAT(TitlesFound(theirs), ElementsAre("Members", "Open"));
        // As on every list of videos: their own saving and watching.
        EXPECT_FALSE(Parse(theirs)["items"][0]["video"]["saved"].Get<bool>());
        SignOut(endpointHelper);
        EXPECT_THAT(TitlesFound(Get(endpointHelper, search)), ElementsAre("Open"));
    });
}

TEST(VideoTranscriptSearchTest, ASearchThatCannotBeLookedForIsA400) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchRouteBad", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        for (const std::string& url : { std::string("/api/video_transcript_search"), SearchUrl(""),
                 SearchUrl("%20"), SearchUrl("%3F"), SearchUrl(std::string(101, 'a')),
                 SearchUrl("%00a%FF") }) {
            const crow::response response = Get(endpointHelper, url);
            EXPECT_EQ(response.code, 400) << url;
            EXPECT_THAT(response.body, HasSubstr("\"q\"")) << url;
        }
        EXPECT_EQ(Get(endpointHelper, SearchUrl(std::string(100, 'a'))).code, 200);
    });
}

class SmallLimits : public Video::VideoLibrarySettingsSource {
public:
    Video::VideoLibrarySettings Read(
        Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        Video::VideoLibrarySettings settings;
        settings.transcriptSearchMaxResults = 1;
        settings.transcriptSearchMaxLength = 5;
        settings.searchTotalsKeepDays = 7;
        return settings;
    }
};

class ClosedGate : public Video::WatchRoutesGate {
public:
    bool IsOpen(Transaction&, DatabaseHelper, Secrets::SecretsHelperPtr) const override {
        return false;
    }
};

TEST(VideoTranscriptSearchTest, TheAppSaysTheLimitsAndWhetherItIsOpen) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchRouteSettings", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "limits@example.com");
        int64_t video = 0;
        for (const char* title : { "One", "Two" }) {
            video = AddPlayableVideo(transaction, testDb, manager, title);
            ASSERT_EQ(Post(endpointHelper, kSave, OneLine(video, "Rest")).code, 200);
        }
        EXPECT_EQ(TitlesFound(Get(endpointHelper, SearchUrl("rest"))).size(), 2u);
        endpointHelper.GetWebApp().SetService<Video::VideoLibrarySettingsSource>(
            std::make_shared<SmallLimits>());
        const crow::response limited = Get(endpointHelper, SearchUrl("rest"));
        EXPECT_EQ(TitlesFound(limited).size(), 1u);
        EXPECT_EQ(Parse(limited)["total"].Get<int64_t>(), 2);
        EXPECT_EQ(Get(endpointHelper, SearchUrl("resting")).code, 400);
        EXPECT_EQ(Parse(Get(endpointHelper, kTotals))["kept_days"].Get<int64_t>(), 7);

        endpointHelper.GetWebApp().SetService<Video::WatchRoutesGate>(std::make_shared<ClosedGate>());
        EXPECT_EQ(Get(endpointHelper, SearchUrl("rest")).code, 404);
        EXPECT_EQ(Get(endpointHelper, SearchUrl("none")).code, 404);
        EXPECT_EQ(Get(endpointHelper, TranscriptUrl(video)).code, 404);
        // Managing goes on, and what was asked while closed wasn't counted.
        EXPECT_EQ(Post(endpointHelper, kSave, OneLine(video, "Later")).code, 200);
        EXPECT_THAT(Parse(Get(endpointHelper, kTotals))["items"].GetArray(), IsEmpty());
    });
}

// ---- GET /api/video_search_totals ----

TEST(VideoSearchTotalsTest, ManagersReadWhatWasLookedForAndNeverByWhom) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SearchTotalsRoute", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.SignInAsNewPerson(transaction, "looked-for@example.com");
        Get(endpointHelper, SearchUrl("sore%20wrists"));
        EXPECT_EQ(Get(endpointHelper, kTotals).code, 403);
        SignOut(endpointHelper);
        Get(endpointHelper, SearchUrl("Sore%20Wrists"));

        SignInAsManager(endpointHelper, transaction, "totals-manager@example.com");
        const crow::response response = Get(endpointHelper, kTotals);
        ASSERT_EQ(response.code, 200) << response.body;
        const Json::Value items = Parse(response)["items"];
        ASSERT_EQ(items.GetArray().size(), 1u);
        EXPECT_EQ(items[0]["words"].Get<std::string>(), "sore wrists");
        EXPECT_EQ(items[0]["count"].Get<int64_t>(), 2);
        EXPECT_EQ(items[0].TryGetChildren()->size(), 3u);
    });
}

}  // namespace
}  // namespace Endpoints
