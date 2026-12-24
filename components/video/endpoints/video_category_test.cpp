#include "endpoints/manage_video_library.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using namespace VideoTest;

std::string S(int64_t id) { return std::to_string(id); }

std::vector<std::string> Names(EndpointTestHelper& endpointHelper) {
    const crow::response response = Get(endpointHelper, "/api/video_categories");
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> names;
    const Json::Value parsed = Parse(response);
    for (const Json::Value& item : parsed["items"].GetArray()) {
        names.push_back(item["name"].Get<std::string>() + ":"
            + std::to_string(item["video_count"].Get<int64_t>()));
    }
    return names;
}

int64_t Save(EndpointTestHelper& endpointHelper, const std::string& body) {
    const crow::response response = Post(endpointHelper, "/api/video_category_save", body);
    EXPECT_EQ(response.code, 200) << response.body;
    return response.code == 200 ? Parse(response)["id"].Get<int64_t>() : 0;
}

TEST(VideoCategoryEndpointTest, ListSaveReorderAndDelete) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CategoryRoutes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "category-manager@example.com");
        const int64_t rope = Save(endpointHelper, R"({"name":" Rope "})");
        const int64_t fabric = Save(endpointHelper, R"({"name":"Fabric"})");
        const int64_t hoop = Save(endpointHelper, R"({"name":"Hoop"})");
        const int64_t video = AddPlayableVideo(transaction, testDb, manager, "Climb");
        FileVideo(transaction, testDb, video, {}, rope, {});
        EXPECT_THAT(Names(endpointHelper), ElementsAre("Rope:1", "Fabric:0", "Hoop:0"));

        // A name is one whatever its capitals; a rename keeps the ID.
        crow::response response = Post(endpointHelper, "/api/video_category_save", R"({"name":"ROPE"})");
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("already a category"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_save", R"({"name":""})").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_save", R"({"name":7})").code, 400);
        EXPECT_EQ(Save(endpointHelper, R"({"id":)" + S(hoop) + R"(,"name":"Lyra"})"), hoop);
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_save",
            R"({"id":999999,"name":"Nothing"})").code, 404);
        // An ID of 0 adds nothing.
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_save", R"({"id":0,"name":"Zero"})").code, 404);

        // The order, whole.
        const std::string order = "[" + S(hoop) + "," + S(rope) + "," + S(fabric) + "]";
        EXPECT_EQ(Post(endpointHelper, "/api/video_categories_reorder",
            R"({"ids":)" + order + "}").code, 200);
        EXPECT_THAT(Names(endpointHelper), ElementsAre("Lyra:0", "Rope:1", "Fabric:0"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_categories_reorder",
            R"({"ids":[)" + S(rope) + "]}").code, 409);
        EXPECT_EQ(Post(endpointHelper, "/api/video_categories_reorder", "{}").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_categories_reorder", R"({"ids":["a"]})").code, 400);
        EXPECT_THAT(Names(endpointHelper), ElementsAre("Lyra:0", "Rope:1", "Fabric:0"));

        // A category in use can't be deleted until its videos are moved.
        response = Post(endpointHelper, "/api/video_category_delete", R"({"id":)" + S(rope) + "}");
        EXPECT_EQ(response.code, 409);
        EXPECT_THAT(response.body, HasSubstr("1 video is in this category"));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "1");
        FileVideo(transaction, testDb, video, {}, fabric, {});
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_delete",
            R"({"id":)" + S(rope) + "}").code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_delete",
            R"({"id":)" + S(rope) + "}").code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_delete", "{}").code, 400);
        EXPECT_THAT(Names(endpointHelper), ElementsAre("Lyra:0", "Fabric:1"));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "1");
    });
}

TEST(VideoCategoryEndpointTest, OnlyAManagerChangesThemAndAnInstructorMayReadThem) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CategoryWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        const std::vector<std::pair<std::string, std::string>> changes = {
            { "/api/video_category_save", R"({"name":"New"})" },
            { "/api/video_category_save", R"({"id":)" + S(rope) + R"(,"name":"Renamed"})" },
            { "/api/video_categories_reorder", R"({"ids":[)" + S(rope) + "]}" },
            { "/api/video_category_delete", R"({"id":)" + S(rope) + "}" },
        };
        const auto allRefusedWith = [&](int code) {
            for (const auto& [url, body] : changes) {
                EXPECT_EQ(Post(endpointHelper, url, body).code, code) << url;
            }
        };

        EXPECT_EQ(Get(endpointHelper, "/api/video_categories").code, 401);
        EXPECT_EQ(Get(endpointHelper, "/api/video_instructor_choices").code, 401);
        allRefusedWith(401);
        const int64_t member = endpointHelper.SignInAsNewPerson(transaction, "category-member@example.com");
        EXPECT_EQ(Get(endpointHelper, "/api/video_categories").code, 403);
        EXPECT_EQ(Get(endpointHelper, "/api/video_instructor_choices").code, 403);
        allRefusedWith(403);

        // An instructor of some video chooses from them, and changes none.
        const int64_t video = AddPlayableVideo(transaction, testDb, member, "Taught");
        FileVideo(transaction, testDb, video, { member }, 0, {});
        EXPECT_THAT(Names(endpointHelper), ElementsAre("Rope:0"));
        EXPECT_EQ(Get(endpointHelper, "/api/video_instructor_choices").code, 403);
        allRefusedWith(403);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT string_agg(name::text, ',') FROM video_categories"), "Rope");

        SignInAsAdmin(endpointHelper, transaction, testDb, "category-admin@example.com");
        EXPECT_THAT(Names(endpointHelper), ElementsAre("Rope:0"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_category_delete",
            R"({"id":)" + S(rope) + "}").code, 200);
    });
}

TEST(VideoCategoryEndpointTest, AnInstructorsCountsAreOfWhatTheyMayWatchOrTeach) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CategoryInstructorCounts", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "catcount-owner@example.com");
        const int64_t gold = AddPermission(transaction, testDb, "catcount_gold");
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        const int64_t fabric = AddCategory(transaction, testDb, "Fabric");
        const int64_t teacher = endpointHelper.SignInAsNewPerson(transaction, "catcount-teacher@example.com");
        const int64_t taught = AddPlayableVideo(transaction, testDb, owner, "Taught");
        const int64_t open = AddPlayableVideo(transaction, testDb, owner, "Open");
        const int64_t hidden = AddPlayableVideo(transaction, testDb, owner, "Private", "private");
        const int64_t paid = AddPlayableVideo(transaction, testDb, owner, "Paid", "permission");
        LimitToPermission(transaction, testDb, paid, gold);
        FileVideo(transaction, testDb, taught, { teacher }, rope, {});
        FileVideo(transaction, testDb, open, {}, rope, {});
        FileVideo(transaction, testDb, hidden, {}, rope, {});
        FileVideo(transaction, testDb, paid, {}, fabric, {});
        const auto counts = [&] {
            std::vector<std::string> described;
            const Json::Value parsed = Parse(Get(endpointHelper, "/api/video_categories"));
            for (const Json::Value& item : parsed["items"].GetArray()) {
                described.push_back(item["name"].Get<std::string>() + ":"
                    + std::to_string(item["video_count"].Get<int64_t>()));
            }
            return described;
        };

        // The instructor has no permission and doesn't own the private one.
        EXPECT_THAT(counts(), ::testing::UnorderedElementsAre("Rope:2", "Fabric:0"));
        SignInAsManager(endpointHelper, transaction, "catcount-manager@example.com");
        EXPECT_THAT(counts(), ::testing::UnorderedElementsAre("Rope:3", "Fabric:1"));
    });
}

}  // namespace
}  // namespace Endpoints
