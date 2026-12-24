#include "endpoints/manage_videos.h"

#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/video_service.h"
#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/admin_table_display_template.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using namespace VideoTest;

constexpr const char* kGoodVideo =
    R"({"title":"Morning flow","description":"Slow","source_url":"https://youtu.be/00123456789",)"
    R"("status":"ready","visibility":"public","duration_ms":61000})";

std::string IdBody(int64_t id) { return R"({"id":)" + std::to_string(id) + "}"; }

std::string LinkBody(int64_t videoId, const std::string& days) {
    return R"({"video_id":)" + std::to_string(videoId) + R"(,"expires_in_days":)" + days + "}";
}

int64_t CountRows(Transaction& transaction, const std::string& table) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM " + table));
}

// Everything the program logs while this lives.
class LogCapture {
public:
    LogCapture()
        : originalOut_(std::cout.rdbuf(buffer_.rdbuf())),
          originalErr_(std::cerr.rdbuf(buffer_.rdbuf())) {}
    ~LogCapture() {
        std::cout.rdbuf(originalOut_);
        std::cerr.rdbuf(originalErr_);
    }
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;
    std::string str() const { return buffer_.str(); }

private:
    std::stringstream buffer_;
    std::streambuf* originalOut_;
    std::streambuf* originalErr_;
};

// ---- who may ----

struct ManagingRequest {
    std::string url;
    std::string body;  // empty: a GET
};

// Each route with a request that would work for a manager.
std::vector<ManagingRequest> ManagingRequests(int64_t videoId, int64_t linkId) {
    std::string update = kGoodVideo;
    update.insert(1, R"("id":)" + std::to_string(videoId) + ",");
    return {
        { "/api/manage_videos", "" },
        { "/api/video_share_links/" + std::to_string(videoId), "" },
        { "/api/video_create", kGoodVideo },
        { "/api/video_update", update },
        { "/api/video_share_link_create", LinkBody(videoId, "0") },
        { "/api/video_share_link_revoke", IdBody(linkId) },
        { "/api/video_delete", IdBody(videoId) },
    };
}

crow::response Send(EndpointTestHelper& endpointHelper, const ManagingRequest& request) {
    return request.body.empty()
        ? Get(endpointHelper, request.url) : Post(endpointHelper, request.url, request.body);
}

TEST(ManageVideosEndpointTest, OnlyAManagerOrAnAdmin) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        // The owner of the video manages it no more than anyone else.
        const int64_t owner = endpointHelper.SignInAsNewPerson(transaction, "who-owner@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, owner, "Untouched");
        const int64_t link = std::stoll(transaction.RunSqlStatementReturningOneValue(
            "INSERT INTO video_share_links (video_id, token_hash, created_by_person_id) "
            "VALUES ($1::bigint, 'who-hash', $2::bigint) RETURNING id",
            std::to_string(video), std::to_string(owner)));
        const std::vector<ManagingRequest> requests = ManagingRequests(video, link);

        endpointHelper.GrantPermissionToPerson(transaction, owner, "another_permission");
        for (const ManagingRequest& request : requests) {
            EXPECT_EQ(Send(endpointHelper, request).code, 403) << request.url;
        }
        SignOut(endpointHelper);
        for (const ManagingRequest& request : requests) {
            EXPECT_EQ(Send(endpointHelper, request).code, 401) << request.url;
        }
        EXPECT_EQ(CountRows(transaction, "videos"), 1);
        EXPECT_EQ(CountRows(transaction, "video_share_links WHERE revoked_at IS NULL"), 1);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT title FROM videos"), "Untouched");

        SignInAsManager(endpointHelper, transaction, "who-manager@example.com");
        for (const ManagingRequest& request : requests) {
            EXPECT_EQ(Send(endpointHelper, request).code, 200) << request.url;
        }
        SignInAsAdmin(endpointHelper, transaction, testDb, "who-admin@example.com");
        EXPECT_EQ(Get(endpointHelper, "/api/manage_videos").code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_create", kGoodVideo).code, 200);
    });
}

TEST(ManageVideosEndpointTest, EveryChangeNeedsACsrfToken) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageCsrf", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        for (const ManagingRequest& request : ManagingRequests(1, 1)) {
            const bool isGet = request.body.empty();
            EXPECT_EQ(PassesCsrfGuardWithoutToken(endpointHelper,
                isGet ? crow::HTTPMethod::Get : crow::HTTPMethod::Post, request.url), isGet) << request.url;
        }
    });
}

// ---- videos ----

TEST(ManageVideosEndpointTest, CreateThenListThenUpdateThenDelete) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageLife", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "life-manager@example.com");
        const int64_t gold = AddPermission(transaction, testDb, "life_gold");

        const crow::response created = Post(endpointHelper, "/api/video_create", kGoodVideo);
        ASSERT_EQ(created.code, 200) << created.body;
        const int64_t id = Parse(created)["id"].Get<int64_t>();
        const auto stored = Video::VideoService(testDb.GetDatabaseHelper()).Load(transaction, id);
        ASSERT_TRUE(stored.has_value());
        EXPECT_EQ(stored->ownerPersonId, manager);

        Json::Value item = Parse(Get(endpointHelper, "/api/manage_videos"))["items"][0];
        EXPECT_EQ(item["id"].Get<int64_t>(), id);
        EXPECT_EQ(item["title"].Get<std::string>(), "Morning flow");
        EXPECT_EQ(item["description"].Get<std::string>(), "Slow");
        EXPECT_EQ(item["status"].Get<std::string>(), "ready");
        EXPECT_EQ(item["visibility"].Get<std::string>(), "public");
        EXPECT_EQ(item["duration_ms"].Get<int64_t>(), 61000);
        EXPECT_EQ(item["source_url"].Get<std::string>(), "https://www.youtube.com/watch?v=00123456789");
        EXPECT_TRUE(item["permission_ids"].Get<Json::JsonArray>().empty());
        EXPECT_TRUE(item["poster_photo_id"].IsNull());
        EXPECT_GT(item["created_at"].Get<int64_t>(), 0);
        EXPECT_GT(item["updated_at"].Get<int64_t>(), 0);

        const std::string update = R"({"id":)" + std::to_string(id)
            + R"(,"title":"Evening","source_url":"https://cdn.example.com/e.mp4","status":"draft",)"
            + R"("visibility":"permission","permission_ids":[)" + std::to_string(gold) + "]}";
        const crow::response updated = Post(endpointHelper, "/api/video_update", update);
        ASSERT_EQ(updated.code, 200) << updated.body;
        EXPECT_EQ(Parse(updated)["id"].Get<int64_t>(), id);
        item = Parse(Get(endpointHelper, "/api/manage_videos"))["items"][0];
        EXPECT_EQ(item["title"].Get<std::string>(), "Evening");
        EXPECT_EQ(item["description"].Get<std::string>(), "");
        EXPECT_TRUE(item["duration_ms"].IsNull());
        EXPECT_EQ(item["source_url"].Get<std::string>(), "https://cdn.example.com/e.mp4");
        ASSERT_EQ(item["permission_ids"].Get<Json::JsonArray>().size(), 1u);
        EXPECT_EQ(item["permission_ids"][0].Get<int64_t>(), gold);

        EXPECT_EQ(Post(endpointHelper, "/api/video_delete", IdBody(id)).code, 200);
        EXPECT_EQ(CountRows(transaction, "videos"), 0);
    });
}

TEST(ManageVideosEndpointTest, TheListHoldsEveryVideoNewestFirst) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageList", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "manage-list-owner@example.com");
        int64_t createdAt = 0;
        int64_t last = 0;
        for (const char* status : { "draft", "ready", "archived" }) {
            for (const char* visibility : { "private", "link" }) {
                last = AddPlayableVideo(transaction, testDb, owner,
                    std::string(status) + " " + visibility, visibility, status);
                transaction.RunSqlStatement(
                    "UPDATE videos SET created_at = $2::bigint WHERE id = $1::bigint",
                    std::to_string(last), std::to_string(++createdAt));
            }
        }
        // One whose stored address no longer checks out: its address is left out.
        transaction.RunSqlStatement(
            "UPDATE video_sources SET external_ref = 'javascript:alert(1)' WHERE video_id = $1::bigint",
            std::to_string(last));
        SignInAsManager(endpointHelper, transaction, "manage-list@example.com");
        const Json::Value body = Parse(Get(endpointHelper, "/api/manage_videos"));
        std::vector<std::string> titles;
        for (const Json::Value& item : body["items"].Get<Json::JsonArray>()) {
            titles.push_back(item["title"].Get<std::string>());
        }
        EXPECT_THAT(titles, ElementsAre("archived link", "archived private", "ready link",
            "ready private", "draft link", "draft private"));
        EXPECT_EQ(body["items"][0]["source_url"].Get<std::string>(), "");
    });
}

TEST(ManageVideosEndpointTest, WhatIsWrongIsRefusedAndNamed) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageRefuse", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "refuse-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Untouched");

        // A good video with one field replaced; "" takes the field out.
        auto with = [&](const std::string& field, const std::string& json) {
            std::map<std::string, std::string> fields = {
                { "id", std::to_string(video) }, { "title", R"("T")" },
                { "source_url", R"("https://youtu.be/00123456789")" },
                { "status", R"("ready")" }, { "visibility", R"("public")" },
            };
            fields[field] = json;
            std::string body;
            for (const auto& [name, value] : fields) {
                if (!value.empty()) {
                    body += (body.empty() ? "{\"" : ",\"") + name + "\":" + value;
                }
            }
            return body + "}";
        };
        for (const auto& [field, json] : std::vector<std::pair<std::string, std::string>>{
                 { "title", "" }, { "title", "5" }, { "title", "null" }, { "title", R"("  ")" },
                 // Not UTF-8 once parsed: an escaped emoji, half of one, and a stray byte.
                 { "title", R"("Yoga \ud83e\uddd8")" }, { "title", R"("Yoga \ud83d")" },
                 { "title", "\"Yoga \xFF\"" },
                 { "description", "[]" }, { "description", R"("Yoga \ud83e\uddd8")" },
                 { "description", R"("Yoga \ud83d")" }, { "description", "\"Yoga \xFF\"" },
                 { "source_url", "" }, { "source_url", R"x("javascript:alert(1)")x" },
                 { "source_url", R"("https://evil.test/embed/00123456789")" },
                 { "status", "" }, { "status", R"("live")" }, { "status", "true" },
                 { "visibility", "" }, { "visibility", R"("permission")" },
                 { "permission_ids", "[1]" }, { "permission_ids", "5" },
                 { "permission_ids", R"(["1"])" }, { "permission_ids", "[1.5]" },
                 { "duration_ms", "-1" }, { "duration_ms", R"("5")" }, { "duration_ms", "1.5" },
             }) {
            // The one that names another field: the list is what's missing.
            const std::string named = json == R"("permission")" ? "permission_ids" : field;
            for (const char* url : { "/api/video_create", "/api/video_update" }) {
                const crow::response response = Post(endpointHelper, url, with(field, json));
                EXPECT_EQ(response.code, 400) << url << " " << field << " " << json;
                EXPECT_THAT(response.body, HasSubstr(named)) << json;
            }
        }
        for (const char* url : { "/api/video_create", "/api/video_update", "/api/video_delete",
                 "/api/video_share_link_create", "/api/video_share_link_revoke" }) {
            for (const char* body : { "", "not json", "[]", "5", "{}", R"({"id":"1"})", R"({"id":0})" }) {
                EXPECT_EQ(Post(endpointHelper, url, body).code, 400) << url << " " << body;
            }
        }
        EXPECT_EQ(CountRows(transaction, "videos WHERE title = 'Untouched'"), 1);
        EXPECT_EQ(CountRows(transaction, "videos"), 1);

        // What isn't there answers what the watching route answers.
        const crow::response missing = Get(endpointHelper, "/api/video/" + std::to_string(video + 1000));
        std::string update = kGoodVideo;
        update.insert(1, R"("id":)" + std::to_string(video + 1000) + ",");
        for (const ManagingRequest& request : std::vector<ManagingRequest>{
                 { "/api/video_update", update },
                 { "/api/video_delete", IdBody(video + 1000) },
                 { "/api/video_share_link_create", LinkBody(video + 1000, "0") },
                 { "/api/video_share_links/" + std::to_string(video + 1000), "" } }) {
            const crow::response response = Send(endpointHelper, request);
            EXPECT_EQ(response.code, 404) << request.url;
            EXPECT_EQ(response.body, missing.body) << request.url;
        }
        EXPECT_EQ(Post(endpointHelper, "/api/video_share_link_revoke", IdBody(1000000)).code, 404);
    });
}

// ---- share links ----

TEST(ManageVideosEndpointTest, AShareLinkFromCreateToRevoke) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageLinks", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "links-manager@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Shared", "link");
        const std::string listUrl = "/api/video_share_links/" + std::to_string(video);
        for (const char* days : { "-1", "3651", "null", R"("7")", "1.5" }) {
            EXPECT_EQ(Post(endpointHelper, "/api/video_share_link_create", LinkBody(video, days)).code, 400) << days;
        }
        // Leaving the days out must not make a link that works for ever.
        EXPECT_EQ(Post(endpointHelper, "/api/video_share_link_create",
            R"({"video_id":)" + std::to_string(video) + "}").code, 400);
        EXPECT_EQ(CountRows(transaction, "video_share_links"), 0);

        crow::response created =
            Post(endpointHelper, "/api/video_share_link_create", LinkBody(video, "7"));
        ASSERT_EQ(created.code, 200) << created.body;
        EXPECT_EQ(created.get_header_value("Cache-Control"), "private, no-store");
        const int64_t link = Parse(created)["id"].Get<int64_t>();
        const std::string body = R"({"token":")" + Parse(created)["token"].Get<std::string>() + "\"}";
        EXPECT_EQ(Post(endpointHelper, "/api/video_by_share", body).code, 200);

        Json::Value item = Parse(Get(endpointHelper, listUrl))["items"][0];
        EXPECT_EQ(item["id"].Get<int64_t>(), link);
        EXPECT_EQ(item["video_id"].Get<int64_t>(), video);
        EXPECT_EQ(item["created_by_person_id"].Get<int64_t>(), manager);
        EXPECT_GT(item["expires_at"].Get<int64_t>(), item["created_at"].Get<int64_t>());
        EXPECT_TRUE(item["revoked_at"].IsNull());

        EXPECT_EQ(Post(endpointHelper, "/api/video_share_link_revoke", IdBody(link)).code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_by_share", body).code, 404);
        item = Parse(Get(endpointHelper, listUrl))["items"][0];
        EXPECT_FALSE(item["revoked_at"].IsNull());

        ASSERT_EQ(Post(endpointHelper, "/api/video_share_link_create", LinkBody(video, "0")).code, 200);
        EXPECT_EQ(CountRows(transaction, "video_share_links WHERE expires_at IS NULL"), 1);
    });
}

// The answer that makes a link is the only place its token is ever seen, and its
// hash is seen nowhere.
TEST(ManageVideosEndpointTest, NoAnswerOrLogLineHoldsATokenOrItsHash) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManageSecrets", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsAdmin(endpointHelper, transaction, testDb, "secrets-admin@example.com");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Shared", "link");
        std::string answers;
        std::string logged;
        std::string token;
        std::string hash;
        {
            LogCapture log;
            const crow::response created =
                Post(endpointHelper, "/api/video_share_link_create", LinkBody(video, "0"));
            token = Parse(created)["token"].Get<std::string>();
            const std::string id = std::to_string(Parse(created)["id"].Get<int64_t>());
            hash = transaction.RunSqlStatementReturningOneValue("SELECT token_hash FROM video_share_links");
            EXPECT_THAT(created.body, Not(HasSubstr(hash)));
            const std::string body = R"({"token":")" + token + "\"}";
            for (const crow::response& response : {
                     Post(endpointHelper, "/api/video_by_share", body),
                     // Broken on purpose: an error must not quote what was sent.
                     Post(endpointHelper, "/api/video_by_share", body + "x"),
                     Post(endpointHelper, "/api/video_by_share", R"({"tokens":")" + token + "\"}"),
                     Get(endpointHelper, "/api/video_share_links/" + std::to_string(video)),
                     Get(endpointHelper, "/api/manage_videos"),
                     Get(endpointHelper, "/api/video/" + std::to_string(video)),
                     Post(endpointHelper, "/api/video_share_link_revoke", R"({"id":)" + id + "}"),
                     Post(endpointHelper, "/api/video_by_share", body) }) {
                answers += response.body + "\n";
            }
            logged = log.str();
        }
        ASSERT_FALSE(token.empty());
        ASSERT_FALSE(hash.empty());
        for (const std::string& secret : { token, hash }) {
            EXPECT_THAT(answers, Not(HasSubstr(secret)));
            EXPECT_THAT(logged, Not(HasSubstr(secret)));
        }
        EXPECT_THAT(answers, Not(HasSubstr("token_hash")));
    });
}

// ---- the form's choice of permissions ----

TEST(ManageVideosEndpointTest, AManagerWhoIsNoAdminChoosesPermissionsButChangesNone) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManagePicker", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        // The framework's seed gives a real database this.
        TableHelpers::AdminTableDisplayTemplate(testDb.GetDatabaseHelper())
            .SetDisplayTemplate(transaction, "permissions", "{name}");
        const std::string gold = std::to_string(AddPermission(transaction, testDb, "picker_gold"));
        const std::string list =
            R"({"table_name":"permissions","search_text":"picker_g","page_size":50})";
        const std::string names =
            R"({"parent_table_name":"permissions","values":[")" + gold + R"("]})";

        EXPECT_EQ(Post(endpointHelper, "/api/get_fk_options", list).code, 401);
        EXPECT_EQ(Post(endpointHelper, "/api/resolve_fk_display", names).code, 401);
        const int64_t member =
            endpointHelper.SignInAsNewPerson(transaction, "picker-member@example.com");
        endpointHelper.GrantPermissionToPerson(transaction, member, "another_permission");
        EXPECT_EQ(Post(endpointHelper, "/api/get_fk_options", list).code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/resolve_fk_display", names).code, 400);

        SignInAsManager(endpointHelper, transaction, "picker-manager@example.com");
        const crow::response listed = Post(endpointHelper, "/api/get_fk_options", list);
        ASSERT_EQ(listed.code, 200) << listed.body;
        const Json::Value choices = Parse(listed);
        ASSERT_EQ(choices["options"].GetArray().size(), 1u);
        EXPECT_EQ(choices["options"].GetArray()[0]["value"].Get<std::string>(), gold);
        EXPECT_EQ(choices["options"].GetArray()[0]["display"].Get<std::string>(), "picker_gold");
        const crow::response named = Post(endpointHelper, "/api/resolve_fk_display", names);
        ASSERT_EQ(named.code, 200) << named.body;
        EXPECT_EQ(Parse(named)["resolved"][gold].Get<std::string>(), "picker_gold");

        // What they chose saves.
        EXPECT_EQ(Post(endpointHelper, "/api/video_create",
            R"({"title":"Gold only","source_url":"https://youtu.be/00123456789","status":"ready",)"
            R"("visibility":"permission","permission_ids":[)" + gold + "]}").code, 200);

        // Choosing is all it opens: not the table's rows, a change to one, or
        // another table's choices.
        const crow::response rows = Get(endpointHelper, "/api/get_table_rows/permissions");
        EXPECT_EQ(rows.code, 400);
        EXPECT_THAT(rows.body, HasSubstr("not an allowed table"));
        EXPECT_EQ(Post(endpointHelper, "/api/update_item",
            R"({"table_name":"permissions","column_name":"id","column_value":")" + gold
                + R"(","value":{"is_pricing_eligible":"true"}})").code, 403);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT is_pricing_eligible FROM permissions WHERE id = $1::bigint", gold), "f");
        EXPECT_EQ(Post(endpointHelper, "/api/get_fk_options", R"({"table_name":"people"})").code, 400);
    });
}

}  // namespace
}  // namespace Endpoints
