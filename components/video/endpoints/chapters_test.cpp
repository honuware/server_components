#include "endpoints/chapters.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/create_video_tables.h"
#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;
using namespace VideoTest;

std::string VideoUrl(int64_t id) { return "/api/video/" + std::to_string(id); }

std::string SaveBody(int64_t videoId, const std::string& chapters) {
    return R"({"video_id":)" + std::to_string(videoId) + R"(,"chapters":)" + chapters + "}";
}

TEST(ChapterEndpointTest, SavedChaptersComeWithTheVideo) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterRoutes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "chapter-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Class");
        EXPECT_TRUE(Parse(Get(endpointHelper, VideoUrl(video)))["chapters"].GetArray().empty());

        const crow::response kindSaved = Post(endpointHelper, "/api/video_chapter_kind_save",
            R"({"name":"Demo","icon":"play","sort_order":3})");
        ASSERT_EQ(kindSaved.code, 200) << kindSaved.body;
        const std::string kind = std::to_string(Parse(kindSaved)["id"].Get<int64_t>());
        const crow::response saved = Post(endpointHelper, "/api/video_chapters_save", SaveBody(video,
            R"([{"start_ms":0,"title":"Hello"},{"start_ms":9000,"title":"See it","kind_id":)" + kind + "}]"));
        ASSERT_EQ(saved.code, 200) << saved.body;
        EXPECT_EQ(Parse(saved)["id"].Get<int64_t>(), video);

        SignOut(endpointHelper);
        const Json::Value chapters = Parse(Get(endpointHelper, VideoUrl(video)))["chapters"];
        ASSERT_EQ(chapters.GetArray().size(), 2u);
        EXPECT_EQ(chapters[0].ToString(),
            R"({"icon":null,"kind":null,"kind_id":null,"start_ms":0,"title":"Hello"})");
        EXPECT_EQ(chapters[1].ToString(), R"({"icon":"play","kind":"Demo","kind_id":)" + kind
            + R"(,"start_ms":9000,"title":"See it"})");
    });
}

TEST(ChapterEndpointTest, NobodyGetsTheChaptersOfAVideoTheyMayNotWatch) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterHidden", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "hidden-manager@example.com");
        std::vector<int64_t> hidden;
        for (const auto& [visibility, status] : std::vector<std::pair<std::string, std::string>>{
                 { "private", "ready" }, { "link", "ready" }, { "permission", "ready" },
                 { "public", "draft" }, { "public", "archived" } }) {
            hidden.push_back(AddPlayableVideo(transaction, testDb, manager, "Hidden", visibility, status));
            ASSERT_EQ(Post(endpointHelper, "/api/video_chapters_save",
                SaveBody(hidden.back(), R"([{"start_ms":0,"title":"Secret part"}])")).code, 200);
            EXPECT_THAT(Get(endpointHelper, VideoUrl(hidden.back())).body, HasSubstr("Secret part"));
        }
        const auto expectHidden = [&] {
            for (int64_t video : hidden) {
                const crow::response response = Get(endpointHelper, VideoUrl(video));
                EXPECT_EQ(response.code, 404);
                EXPECT_THAT(response.body, Not(HasSubstr("Secret part")));
            }
            EXPECT_THAT(Get(endpointHelper, "/api/videos").body, Not(HasSubstr("Secret part")));
        };
        endpointHelper.SignInAsNewPerson(transaction, "hidden-member@example.com");
        expectHidden();
        SignOut(endpointHelper);
        expectHidden();
    });
}

// A share link opens the video, and its chapters with it, for as long as it works.
TEST(ChapterEndpointTest, AShareLinkBringsTheChaptersWhileItWorks) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterShared", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "shared-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Shared", "link");
        ASSERT_EQ(Post(endpointHelper, "/api/video_chapters_save", SaveBody(video,
            R"([{"start_ms":0,"title":"First part"},{"start_ms":9000,"title":"Second part"}])")).code, 200);
        const crow::response link = Post(endpointHelper, "/api/video_share_link_create",
            R"({"video_id":)" + std::to_string(video) + R"(,"expires_in_days":0})");
        ASSERT_EQ(link.code, 200) << link.body;
        const std::string token = Parse(link)["token"].Get<std::string>();
        const std::string linkId = std::to_string(Parse(link)["id"].Get<int64_t>());

        SignOut(endpointHelper);
        const auto open = [&](const std::string& withToken) {
            return Post(endpointHelper, "/api/video_by_share", R"({"token":")" + withToken + "\"}");
        };
        const auto expectNothing = [&](const std::string& withToken) {
            const crow::response refused = open(withToken);
            EXPECT_EQ(refused.code, 404);
            EXPECT_THAT(refused.body, Not(HasSubstr("part")));
        };
        const crow::response shared = open(token);
        ASSERT_EQ(shared.code, 200) << shared.body;
        const Json::Value chapters = Parse(shared)["chapters"];
        ASSERT_EQ(chapters.GetArray().size(), 2u);
        EXPECT_EQ(chapters[0].ToString(),
            R"({"icon":null,"kind":null,"kind_id":null,"start_ms":0,"title":"First part"})");
        EXPECT_EQ(chapters[1]["title"].Get<std::string>(), "Second part");
        // The link alone opens it: the video's own address still doesn't.
        EXPECT_EQ(Get(endpointHelper, VideoUrl(video)).code, 404);
        expectNothing(token + "x");

        // A private video isn't opened by its links.
        transaction.RunSqlStatement("UPDATE videos SET visibility = 'private'");
        expectNothing(token);
        transaction.RunSqlStatement("UPDATE videos SET visibility = 'link'");
        EXPECT_EQ(open(token).code, 200);
        transaction.RunSqlStatement(
            "UPDATE video_share_links SET revoked_at = now_us() WHERE id = $1::bigint", linkId);
        expectNothing(token);
    });
}

TEST(ChapterEndpointTest, WhatIsWrongAnswers400And404) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterWrong", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "wrong-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Class");
        const std::string id = std::to_string(video);
        ASSERT_EQ(Post(endpointHelper, "/api/video_chapters_save",
            SaveBody(video, R"([{"start_ms":0,"title":"Kept"}])")).code, 200);
        for (const std::string& bad : std::vector<std::string>{
                 "[]", "{}", R"({"video_id":)" + id + "}", SaveBody(video, "null"),
                 SaveBody(video, R"(["x"])"), SaveBody(video, R"([{"title":"No start"}])"),
                 SaveBody(video, R"([{"start_ms":"0","title":"A"}])"),
                 SaveBody(video, R"([{"start_ms":0,"title":5}])"),
                 SaveBody(video, R"([{"start_ms":0,"title":"A","kind_id":"1"}])"),
                 SaveBody(video, R"([{"start_ms":0,"title":"A","kind_id":999999}])"),
                 SaveBody(video, R"([{"start_ms":5,"title":"A"},{"start_ms":5,"title":"B"}])") }) {
            EXPECT_EQ(Post(endpointHelper, "/api/video_chapters_save", bad).code, 400) << bad;
        }
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapters_save", SaveBody(video + 1000, "[]")).code, 404);
        EXPECT_THAT(Get(endpointHelper, VideoUrl(video)).body, HasSubstr("Kept"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_save", R"({"name":""})").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_save", R"({"name":3})").code, 400);
        for (const char* unknown : { "0", "-1", "999999" }) {
            EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_save",
                std::string(R"({"name":"New","id":)") + unknown + "}").code, 404) << unknown;
        }
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_delete", "{}").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_delete", R"({"id":999999})").code, 404);
    });
}

TEST(ChapterEndpointTest, KindsAreListedChangedAndDeletedUnlessInUse) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterKindRoutes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsAdmin(endpointHelper, transaction, testDb, "kind-admin@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Class");
        PopulateChapterKinds(transaction);
        const Json::Value items = Parse(Get(endpointHelper, "/api/video_chapter_kinds"))["items"];
        ASSERT_EQ(items.GetArray().size(), 5u);
        EXPECT_EQ(items[0]["name"].Get<std::string>(), "Explanation");
        const std::string id = std::to_string(items[0]["id"].Get<int64_t>());
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_save",
            R"({"name":"Theory","sort_order":9,"id":)" + id + "}").code, 200);
        EXPECT_THAT(Get(endpointHelper, "/api/video_chapter_kinds").body, HasSubstr("Theory"));

        ASSERT_EQ(Post(endpointHelper, "/api/video_chapters_save",
            SaveBody(video, R"([{"start_ms":0,"title":"A","kind_id":)" + id + "}]")).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_delete", R"({"id":)" + id + "}").code, 409);
        ASSERT_EQ(Post(endpointHelper, "/api/video_chapters_save", SaveBody(video, "[]")).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_delete", R"({"id":)" + id + "}").code, 200);
        EXPECT_THAT(Get(endpointHelper, "/api/video_chapter_kinds").body, Not(HasSubstr("Theory")));
    });
}

TEST(ChapterEndpointTest, OnlyAManagerAndOnlyWithACsrfToken) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = endpointHelper.SignInAsNewPerson(transaction, "chapter-owner@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, owner, "Mine");
        const std::vector<std::pair<std::string, std::string>> posts = {
            { "/api/video_chapters_save", SaveBody(video, R"([{"start_ms":0,"title":"A"}])") },
            { "/api/video_chapter_kind_save", R"({"name":"New"})" },
            { "/api/video_chapter_kind_delete", R"({"id":1})" },
        };
        const auto expectRefused = [&](int code) {
            for (const auto& [url, body] : posts) {
                EXPECT_EQ(Post(endpointHelper, url, body).code, code) << url;
            }
            EXPECT_EQ(Get(endpointHelper, "/api/video_chapter_kinds").code, code);
        };
        expectRefused(403);
        SignOut(endpointHelper);
        expectRefused(401);
        for (const auto& [url, body] : posts) {
            EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, crow::HTTPMethod::Post, url)) << url;
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT (SELECT count(*) FROM video_chapters) + (SELECT count(*) FROM chapter_kinds)"), "0");
    });
}

}  // namespace
}  // namespace Endpoints
