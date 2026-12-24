#include "endpoints/manage_video_library.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "test/src/util/database_test_helper.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using namespace VideoTest;

std::string S(int64_t id) { return std::to_string(id); }

// "name:video_count" and "!" for a tag that keeps an order.
std::vector<std::string> Tags(EndpointTestHelper& endpointHelper) {
    const crow::response response = Get(endpointHelper, "/api/video_tags");
    EXPECT_EQ(response.code, 200) << response.body;
    std::vector<std::string> tags;
    const Json::Value parsed = Parse(response);
    for (const Json::Value& item : parsed["items"].GetArray()) {
        tags.push_back(item["name"].Get<std::string>() + ":"
            + std::to_string(item["video_count"].Get<int64_t>())
            + (item["ordered"].Get<bool>() ? "!" : ""));
    }
    return tags;
}

// "title:position" of the tag's videos, from a 200 or from a 409's body.
std::vector<std::string> Order(const crow::response& response) {
    std::vector<std::string> order;
    const Json::Value parsed = Parse(response);
    for (const Json::Value& item : parsed["items"].GetArray()) {
        order.push_back(item["title"].Get<std::string>() + ":"
            + (item["position"].IsNull() ? "-" : std::to_string(item["position"].Get<int64_t>())));
    }
    return order;
}

std::string OrderBody(int64_t tagId, const std::vector<int64_t>& videoIds) {
    std::string ids;
    for (int64_t id : videoIds) {
        ids += (ids.empty() ? "" : ",") + S(id);
    }
    return R"({"tag_id":)" + S(tagId) + R"(,"video_ids":[)" + ids + "]}";
}

TEST(VideoTagEndpointTest, ListRenameMergeAndDelete) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TagRoutes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "tag-manager@example.com");
        const int64_t first = AddPlayableVideo(transaction, testDb, manager, "First");
        const int64_t second = AddPlayableVideo(transaction, testDb, manager, "Second");
        FileVideo(transaction, testDb, first, {}, 0, { "Handstand", "Handstands", "Rope" });
        FileVideo(transaction, testDb, second, {}, 0, { "Handstands" });
        const int64_t stays = TagId(transaction, testDb, "Handstand");
        const int64_t goes = TagId(transaction, testDb, "Handstands");
        const int64_t rope = TagId(transaction, testDb, "Rope");
        TableHelpers::VideoTags(testDb.GetDatabaseHelper()).SaveOrder(transaction, stays, { first });
        EXPECT_THAT(Tags(endpointHelper), ElementsAre("Handstand:1!", "Handstands:2", "Rope:1"));

        // A name another tag has is refused: the two are merged instead.
        crow::response response = Post(endpointHelper, "/api/video_tag_rename",
            R"({"id":)" + S(goes) + R"(,"name":"handstand"})");
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("Merge"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_rename",
            R"({"id":)" + S(rope) + R"(,"name":" Aerial rope "})").code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_rename",
            R"({"id":999999,"name":"Nothing"})").code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_rename", R"({"name":"No id"})").code, 400);

        // Merging keeps the order of the tag that stays.
        response = Post(endpointHelper, "/api/video_tag_merge",
            R"({"id":)" + S(goes) + R"(,"into_id":)" + S(stays) + "}");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Parse(response)["id"].Get<int64_t>(), stays);
        EXPECT_THAT(Tags(endpointHelper), ElementsAre("Aerial rope:1", "Handstand:2!"));
        response = Get(endpointHelper, "/api/video_tag_videos/" + S(stays));
        EXPECT_EQ(Parse(response)["tag"]["name"].Get<std::string>(), "Handstand");
        EXPECT_THAT(Order(response), ElementsAre("First:1", "Second:-"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_merge",
            R"({"id":)" + S(stays) + R"(,"into_id":)" + S(stays) + "}").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_merge",
            R"({"id":)" + S(goes) + R"(,"into_id":)" + S(stays) + "}").code, 404);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_merge", R"({"id":)" + S(stays) + "}").code, 400);

        // Deleting a tag takes it off its videos, which stay.
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_delete", R"({"id":)" + S(stays) + "}").code, 200);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_delete", R"({"id":)" + S(stays) + "}").code, 404);
        EXPECT_THAT(Tags(endpointHelper), ElementsAre("Aerial rope:1"));
        EXPECT_EQ(Get(endpointHelper, "/api/video_tag_videos/" + S(stays)).code, 404);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "2");
    });
}

TEST(VideoTagEndpointTest, AnOrderThatMissesAVideoIsA409WithTheCurrentList) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TagOrder", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t manager = SignInAsManager(endpointHelper, transaction, "order-manager@example.com");
        const int64_t one = AddPlayableVideo(transaction, testDb, manager, "One");
        const int64_t two = AddPlayableVideo(transaction, testDb, manager, "Two", "private", "draft");
        FileVideo(transaction, testDb, one, {}, 0, { "Progression" });
        FileVideo(transaction, testDb, two, {}, 0, { "Progression" });
        const int64_t tag = TagId(transaction, testDb, "Progression");
        const std::string list = "/api/video_tag_videos/" + S(tag);

        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", OrderBody(tag, { two, one })).code, 200);
        EXPECT_THAT(Order(Get(endpointHelper, list)), ElementsAre("Two:1", "One:2"));

        // Someone adds a video to the tag before the next order is saved.
        const int64_t three = AddPlayableVideo(transaction, testDb, manager, "Three");
        FileVideo(transaction, testDb, three, {}, 0, { "Progression" });
        crow::response response =
            Post(endpointHelper, "/api/video_tag_order_save", OrderBody(tag, { one, two }));
        EXPECT_EQ(response.code, 409);
        // The answer has the list as it is now, the new video in it.
        EXPECT_THAT(Order(response), ElementsAre("Two:1", "One:2", "Three:-"));
        EXPECT_EQ(Parse(response)["tag"]["id"].Get<int64_t>(), tag);
        EXPECT_THAT(Order(Get(endpointHelper, list)), ElementsAre("Two:1", "One:2", "Three:-"));
        // One named twice, and none at all, are the same conflict.
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            OrderBody(tag, { one, one, two })).code, 409);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", OrderBody(tag, {})).code, 409);

        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            OrderBody(tag, { three, one, two })).code, 200);
        EXPECT_THAT(Order(Get(endpointHelper, list)), ElementsAre("Three:1", "One:2", "Two:3"));

        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            R"({"tag_id":)" + S(tag) + "}").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            R"({"tag_id":)" + S(tag) + R"(,"video_ids":"all"})").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", "{}").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", OrderBody(999999, {})).code, 404);
        // Taking the order off the tag.
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            R"({"tag_id":)" + S(tag) + R"(,"ordered":false})").code, 200);
        EXPECT_THAT(Order(Get(endpointHelper, list)), ElementsAre("Three:-", "Two:-", "One:-"));
    });
}

TEST(VideoTagEndpointTest, WhoMayManageTagsAndPutOneInOrder) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TagWho", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "tagwho-owner@example.com");
        const int64_t taught = AddPlayableVideo(transaction, testDb, owner, "Taught");
        const int64_t notTaught = AddPlayableVideo(transaction, testDb, owner, "Not taught");
        FileVideo(transaction, testDb, taught, {}, 0, { "Theirs" });
        FileVideo(transaction, testDb, notTaught, {}, 0, { "Theirs", "Not theirs" });
        const int64_t theirs = TagId(transaction, testDb, "Theirs");
        const int64_t notTheirs = TagId(transaction, testDb, "Not theirs");
        const std::vector<std::pair<std::string, std::string>> managing = {
            { "/api/video_tag_rename", R"({"id":)" + S(theirs) + R"(,"name":"Renamed"})" },
            { "/api/video_tag_merge", R"({"id":)" + S(theirs) + R"(,"into_id":)" + S(notTheirs) + "}" },
            { "/api/video_tag_delete", R"({"id":)" + S(theirs) + "}" },
        };
        const auto managingRefusedWith = [&](int code) {
            for (const auto& [url, body] : managing) {
                EXPECT_EQ(Post(endpointHelper, url, body).code, code) << url;
            }
        };
        const std::string theirOrder = OrderBody(theirs, { notTaught, taught });

        EXPECT_EQ(Get(endpointHelper, "/api/video_tags").code, 401);
        EXPECT_EQ(Get(endpointHelper, "/api/video_tag_videos/" + S(theirs)).code, 401);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", theirOrder).code, 401);
        managingRefusedWith(401);

        const int64_t teacher = endpointHelper.SignInAsNewPerson(transaction, "tagwho-teacher@example.com");
        EXPECT_EQ(Get(endpointHelper, "/api/video_tags").code, 403);
        EXPECT_EQ(Get(endpointHelper, "/api/video_tag_videos/" + S(theirs)).code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", theirOrder).code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", "{}").code, 403);
        managingRefusedWith(403);

        // An instructor puts in order any tag one of their videos has, and no other.
        FileVideo(transaction, testDb, taught, { teacher }, 0, { "Theirs" });
        EXPECT_EQ(Get(endpointHelper, "/api/video_tags").code, 200);
        EXPECT_THAT(Order(Get(endpointHelper, "/api/video_tag_videos/" + S(theirs))),
            ElementsAre("Not taught:-", "Taught:-"));
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", theirOrder).code, 200);
        EXPECT_THAT(Order(Get(endpointHelper, "/api/video_tag_videos/" + S(theirs))),
            ElementsAre("Not taught:1", "Taught:2"));
        EXPECT_EQ(Get(endpointHelper, "/api/video_tag_videos/" + S(notTheirs)).code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            OrderBody(notTheirs, { notTaught })).code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save", OrderBody(999999, {})).code, 403);
        managingRefusedWith(403);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_tag_assignments WHERE position IS NOT NULL AND tag_id = "
                + S(notTheirs)), "0");

        SignInAsAdmin(endpointHelper, transaction, testDb, "tagwho-admin@example.com");
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            OrderBody(notTheirs, { notTaught })).code, 200);
        EXPECT_EQ(Post(endpointHelper, managing[0].first, managing[0].second).code, 200);
        EXPECT_EQ(Post(endpointHelper, managing[1].first, managing[1].second).code, 200);
    });
}

TEST(VideoTagEndpointTest, AnInstructorIsOfferedNoTagOfAVideoTheyMayNotSee) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TagInstructorList", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "taglist-owner@example.com");
        const int64_t gold = AddPermission(transaction, testDb, "taglist_gold");
        const int64_t teacher = endpointHelper.SignInAsNewPerson(transaction, "taglist-teacher@example.com");
        const int64_t taught = AddPlayableVideo(transaction, testDb, owner, "Taught");
        const int64_t taughtDraft = AddPlayableVideo(transaction, testDb, owner, "Taught draft", "private", "draft");
        const int64_t hidden = AddPlayableVideo(transaction, testDb, owner, "Private", "private");
        const int64_t paid = AddPlayableVideo(transaction, testDb, owner, "Paid", "permission");
        LimitToPermission(transaction, testDb, paid, gold);
        FileVideo(transaction, testDb, taught, { teacher }, 0, { "Theirs", "Shared" });
        FileVideo(transaction, testDb, taughtDraft, { teacher }, 0, { "Draft only" });
        FileVideo(transaction, testDb, hidden, {}, 0, { "Shared", "Private only" });
        FileVideo(transaction, testDb, paid, {}, 0, { "Shared", "Paid only" });

        const crow::response theirs = Get(endpointHelper, "/api/video_tags");
        EXPECT_THAT(Tags(endpointHelper), ElementsAre("Draft only:1", "Shared:1", "Theirs:1"));
        EXPECT_THAT(theirs.body, ::testing::Not(HasSubstr("Private only")));
        EXPECT_THAT(theirs.body, ::testing::Not(HasSubstr("Paid only")));

        // They put "Shared" in order whole, and the two videos they may not
        // watch are places in it with no title: in the list, and in a 409's.
        const int64_t shared = TagId(transaction, testDb, "Shared");
        const auto described = [&](const crow::response& response) {
            std::vector<std::string> items;
            const Json::Value parsed = Parse(response);
            for (const Json::Value& item : parsed["items"].GetArray()) {
                items.push_back(item["hidden"].Get<bool>()
                    ? std::string(item["title"].IsNull() && item["status"].IsNull() ? "(hidden)" : "(told)")
                    : item["title"].Get<std::string>());
            }
            return items;
        };
        crow::response order = Get(endpointHelper, "/api/video_tag_videos/" + S(shared));
        ASSERT_EQ(order.code, 200) << order.body;
        EXPECT_THAT(described(order), ::testing::UnorderedElementsAre("Taught", "(hidden)", "(hidden)"));
        EXPECT_THAT(order.body, ::testing::Not(HasSubstr("\"Private\"")));
        EXPECT_THAT(order.body, ::testing::Not(HasSubstr("\"Paid\"")));
        order = Post(endpointHelper, "/api/video_tag_order_save", OrderBody(shared, { taught }));
        ASSERT_EQ(order.code, 409) << order.body;
        EXPECT_THAT(described(order), ::testing::UnorderedElementsAre("Taught", "(hidden)", "(hidden)"));
        EXPECT_THAT(order.body, ::testing::Not(HasSubstr("\"Private\"")));
        EXPECT_THAT(order.body, ::testing::Not(HasSubstr("\"Paid\"")));
        EXPECT_EQ(Post(endpointHelper, "/api/video_tag_order_save",
            OrderBody(shared, { paid, taught, hidden })).code, 200);

        SignInAsManager(endpointHelper, transaction, "taglist-manager@example.com");
        EXPECT_THAT(Tags(endpointHelper),
            ElementsAre("Draft only:1", "Paid only:1", "Private only:1", "Shared:3!", "Theirs:1"));
        EXPECT_THAT(described(Get(endpointHelper, "/api/video_tag_videos/" + S(shared))),
            ElementsAre("Paid", "Taught", "Private"));
    });
}

}  // namespace
}  // namespace Endpoints
