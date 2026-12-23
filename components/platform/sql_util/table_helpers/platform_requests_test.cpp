#include "sql_util/table_helpers/platform_requests.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "db_schema/platform_requests.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;

NewPlatformRequest Request(const std::string& site, std::string_view kind, const std::string& words) {
    return {site, "Studio " + site, "Sam Staff", "staff", "sam@example.com", std::string(kind), words,
        "Reports"};
}

std::vector<std::string> Words(const KeyValueTableArray& rows) {
    std::vector<std::string> words;
    for (const KeyValueTable& row : rows) {
        words.push_back(row.at(std::string(DbSchema::kPlatformRequestsWords)));
    }
    return words;
}

TEST(PlatformRequestsTableTest, RequestsComeNewestFirstAPageAtATimeAndPerStudio) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PlatformRequestsList", [&](Transaction& transaction) {
        PlatformRequests requests(testDb.GetDatabaseHelper());
        const auto add = [&](const std::string& site, const std::string& words) {
            return requests.AddRequest(
                transaction, Request(site, DbSchema::kPlatformRequestsKindQuestion, words));
        };
        add("a", "one");
        const int64_t two = add("b", "two");
        add("a", "three");

        EXPECT_THAT(Words(requests.GetRequests(transaction, 0, 10)), ElementsAre("three", "two", "one"));
        EXPECT_THAT(Words(requests.GetRequests(transaction, 0, 1)), ElementsAre("three"));
        EXPECT_THAT(Words(requests.GetRequests(transaction, two, 10)), ElementsAre("one"));
        EXPECT_THAT(Words(requests.GetRequestsFrom(transaction, "a", 0, 10)), ElementsAre("three", "one"));
        EXPECT_THAT(Words(requests.GetRequestsFrom(transaction, "a", two, 10)), ElementsAre("one"));
        EXPECT_TRUE(requests.GetRequestsFrom(transaction, "c", 0, 10).empty());

        const KeyValueTable row = requests.GetRequest(transaction, two);
        EXPECT_EQ(row.at("site_key"), "b");
        EXPECT_EQ(row.at("studio_name"), "Studio b");
        EXPECT_EQ(row.at("sender_email"), "sam@example.com");
        EXPECT_EQ(row.at("page"), "Reports");
        EXPECT_EQ(row.at("status"), "new");
        EXPECT_GT(std::stoll(row.at("created_us")), 0);
        EXPECT_TRUE(requests.GetRequest(transaction, two + 1000).empty());
    });
}

TEST(PlatformRequestsTableTest, ARequestIsAnsweredOnceAndOnlyAsItsKind) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PlatformRequestsAnswer", [&](Transaction& transaction) {
        PlatformRequests requests(testDb.GetDatabaseHelper());
        const int64_t id = requests.AddRequest(
            transaction, Request("a", DbSchema::kPlatformRequestsKindFeatureRequest, "Dark mode"));

        EXPECT_TRUE(requests.Answer(transaction, id, DbSchema::kPlatformRequestsKindQuestion,
            DbSchema::kPlatformRequestsStatusAnswered, "Press it").empty()) << "not a question";
        EXPECT_EQ(requests.GetRequest(transaction, id).at("status"), "new");

        const KeyValueTable declined = requests.Answer(transaction, id,
            DbSchema::kPlatformRequestsKindFeatureRequest, DbSchema::kPlatformRequestsStatusDeclined,
            "Too few ask");
        EXPECT_EQ(declined.at("status"), "declined");
        EXPECT_EQ(declined.at("answer"), "Too few ask");
        EXPECT_GT(std::stoll(declined.at("answered_us")), 0);

        EXPECT_TRUE(requests.Answer(transaction, id, DbSchema::kPlatformRequestsKindFeatureRequest,
            DbSchema::kPlatformRequestsStatusApproved, "").empty()) << "answered already";
        EXPECT_EQ(requests.GetRequest(transaction, id).at("status"), "declined");
    });
}

}  // namespace
}  // namespace TableHelpers
