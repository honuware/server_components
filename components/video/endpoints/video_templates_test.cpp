#include "endpoints/video_templates.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/site_assets.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using namespace VideoTest;

constexpr const char* kSave = "/api/video_template_save";
constexpr const char* kDelete = "/api/video_template_delete";
constexpr const char* kList = "/api/video_templates";
constexpr const char* kGood =
    R"({"name":"Calm","kind":"intro","is_default":true,"design":{"version":1,"logo":{"asset":"logo.png"}}})";

TEST(VideoTemplateEndpointTest, SaveListReplaceDelete) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplateRoutes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignInAsManager(endpointHelper, transaction, "template-manager@example.com");
        // The asset has to be there first.
        const crow::response refused = Post(endpointHelper, kSave, kGood);
        EXPECT_EQ(refused.code, 400);
        EXPECT_THAT(refused.body, HasSubstr("assets"));
        TableHelpers::SiteAssets(testDb.GetDatabaseHelper())
            .PutAsset(transaction, "logo.png", "png", "bytes");
        const crow::response saved = Post(endpointHelper, kSave, kGood);
        ASSERT_EQ(saved.code, 200) << saved.body;
        const std::string id = std::to_string(Parse(saved)["id"].Get<int64_t>());

        const Json::Value items = Parse(Get(endpointHelper, kList))["items"];
        ASSERT_EQ(items.GetArray().size(), 1u);
        const Json::Value& item = items[0];
        EXPECT_EQ(item["name"].Get<std::string>(), "Calm");
        EXPECT_EQ(item["kind"].Get<std::string>(), "intro");
        EXPECT_TRUE(item["is_default"].Get<bool>());
        EXPECT_EQ(item["design"]["logo"]["asset"].Get<std::string>(), "logo.png");
        EXPECT_EQ(item["assets"].ToString(), R"(["logo.png"])");
        EXPECT_GT(item["created_at"].Get<int64_t>(), 0);
        EXPECT_GT(item["updated_at"].Get<int64_t>(), 0);

        EXPECT_EQ(Post(endpointHelper, kSave,
            R"({"name":"Loud","kind":"intro","design":{"version":1},"id":)" + id + "}").code, 200);
        EXPECT_THAT(Get(endpointHelper, kList).body, HasSubstr("Loud"));
        EXPECT_EQ(Post(endpointHelper, kDelete, R"({"id":)" + id + "}").code, 200);
        EXPECT_EQ(Post(endpointHelper, kDelete, R"({"id":)" + id + "}").code, 404);
        EXPECT_TRUE(Parse(Get(endpointHelper, kList))["items"].GetArray().empty());
    });
}

TEST(VideoTemplateEndpointTest, WhatIsWrongAnswers400And404) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplateWrong", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignInAsAdmin(endpointHelper, transaction, testDb, "template-admin@example.com");
        for (const char* bad : { "[]", "{}", R"({"name":"A","kind":"intro"})",
                 R"({"name":5,"kind":"intro","design":{"version":1}})",
                 R"({"name":"A","kind":"poster","design":{"version":1}})",
                 R"({"name":"A","kind":"intro","design":{"version":2}})",
                 R"({"name":"A","kind":"intro","design":"{}"})",
                 R"({"name":"A","kind":"intro","is_default":"yes","design":{"version":1}})",
                 R"({"name":"A","kind":"intro","assets":"logo.png","design":{"version":1}})",
                 R"({"name":"A","kind":"intro","assets":[1],"design":{"version":1}})" }) {
            EXPECT_EQ(Post(endpointHelper, kSave, bad).code, 400) << bad;
        }
        for (const char* unknown : { "0", "-1", "999999" }) {
            EXPECT_EQ(Post(endpointHelper, kSave,
                std::string(R"({"name":"A","kind":"intro","design":{"version":1},"id":)") + unknown + "}").code,
                404) << unknown;
        }
        EXPECT_EQ(Post(endpointHelper, kDelete, "{}").code, 400);
        EXPECT_TRUE(Parse(Get(endpointHelper, kList))["items"].GetArray().empty());
    });
}

TEST(VideoTemplateEndpointTest, OnlyAManagerAndOnlyWithACsrfToken) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplateWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.SignInAsNewPerson(transaction, "template-member@example.com");
        const auto expectRefused = [&](int code) {
            EXPECT_EQ(Get(endpointHelper, kList).code, code);
            EXPECT_EQ(Post(endpointHelper, kSave, R"({"name":"A","kind":"intro","design":{"version":1}})").code, code);
            EXPECT_EQ(Post(endpointHelper, kDelete, R"({"id":1})").code, code);
        };
        expectRefused(403);
        SignOut(endpointHelper);
        expectRefused(401);
        EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, crow::HTTPMethod::Post, kSave));
        EXPECT_FALSE(PassesCsrfGuardWithoutToken(endpointHelper, crow::HTTPMethod::Post, kDelete));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM video_templates"), "0");
    });
}

}  // namespace
}  // namespace Endpoints
